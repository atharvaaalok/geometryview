// The protocol against the Mac app (ADR 0020, decision 11): a program drives the app through the
// launcher, which the app's network service joins, and the app answers as the page does. The
// sandbox: a helper started as the importer is, by the helper service, cannot reach the network at
// all; the app can, for WebKit (ADR 0023, X5). And extensions inside the app: sandboxed as on the
// page, on the app's own hub, then moved to the launcher's as the app joins it.
//
// It runs a copy of the release build, with GEOMETRYVIEW_E2E_APP=1, on a Mac. The copy is the
// app as built but for three things: its own bundle id, so its settings and caches are its own and
// nothing sent to it can reach the person's app; the network service may also read this test's
// run.json, as it reads ~/.geometryview/run.json; and a probe helper for --network-probe, beside the
// importer in the helper service. It is unregistered from Launch Services when done.

import { execFile, execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import { copyFileSync, existsSync, mkdtempSync, readFileSync, realpathSync, rmSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { connect } from "../client/index.mjs";
import { importModel, nativeAvailable, render } from "../src/native.mjs";
import { writeRunFile } from "../src/run-file.mjs";
import { startViewer } from "../src/web.mjs";
import { acceptWebSocket } from "../src/websocket.mjs";
import { boxMesh } from "./box-mesh.mjs";
import { zip } from "./zip-writer.mjs";

const run = promisify(execFile);
const root = fileURLToPath(new URL("../../", import.meta.url));
const built = join(root, "build/release/App/GeometryView.app");
const fixtures = process.env.GEOMETRYVIEW_FIXTURES ?? join(root, "test-models");
const model = join(fixtures, "models/ple120_gearbox.step");
const enabled = process.env.GEOMETRYVIEW_E2E_APP === "1" && process.platform === "darwin" &&
                existsSync(built) && existsSync(model);
const lsregister = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister";

let folder, home, copy, viewer, log, catalogueServer;

const until = async (check, ms) => {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (await check()) return true;
    await new Promise((done) => setTimeout(done, 50));
  }
  return check();
};

// A linter, as glint ships: its program a file of its package, started when the person presses
// its Run, which shows while a STEP file is open; it reads the file and draws on the model.
const lint = Buffer.from(zip([
  { path: "geometryview-extension.json", text: JSON.stringify({
    schema: "geometryview.extension/1", id: "com.example.lint", name: "Lint", publisher: "Example", version: "1.0.0",
    description: "Checks a design.", engines: { geometryview: ">=0.11.0", api: [2] },
    outside: { any: { command: "bin/lint", start: "asked" } }, permissions: { files: ["open"] },
    contributes: { commands: [{ id: "run", title: "Run the linter", toolbar: "alert", when: { files: ["step"] } }] } }) },
  { path: "bin/lint", mode: 0o100755, text: `#!/bin/sh\nexec "${process.execPath}" "$(dirname "$0")/../lint.mjs"\n` },
  { path: "lint.mjs", text: `
    import { connect } from ${JSON.stringify(new URL("../client/index.mjs", import.meta.url).href)};
    const viewer = await connect({ protocols: [2] });
    viewer.on("command", async ({ command }) => {
      if (command !== "run") return;
      const read = await viewer.request("files.read", { document: 0, offset: 0, length: 12 });
      const { min, max } = await viewer.request("describe");
      const drawn = await viewer.request("draw.set", { id: "findings", items: [
        { kind: "line", points: [min, max], colour: "#ff0000", width: 4 }] });
      await viewer.request("storage.set", { values: { header: Buffer.from(read.bytes, "base64").toString(), drawn } });
    });
    await viewer.request("commands.set", { commands: [{ id: "run", title: "Run the linter", toolbar: "alert" }] });
    setInterval(() => {}, 1000);
  ` },
]));

const plist = (entries) => `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>${entries}</dict></plist>
`;

before(async () => {
  if (!enabled) return;
  folder = realpathSync(mkdtempSync(join(tmpdir(), "geometryview-app-")));
  home = join(folder, "home");
  copy = join(folder, "app.noindex/GeometryViewE2E.app");
  execFileSync("ditto", [built, copy]);
  execFileSync("plutil", ["-replace", "CFBundleIdentifier", "-string", "com.aalok.geometryview.e2e",
                          join(copy, "Contents/Info.plist")]);
  const sign = (entitlements, path) =>
    execFileSync("codesign", ["--force", "--sign", "-", "--options", "runtime", "--entitlements", entitlements, path],
                 { stdio: "ignore" });
  const helpers = join(copy, "Contents/XPCServices/GeometryViewHelpers.xpc");
  const probe = join(helpers, "Contents/MacOS/geometryview-netprobe");
  execFileSync("clang", ["-O2", "-o", probe, join(root, "Tests/sandbox/netprobe.c")]);
  sign(join(root, "App/Resources/Helper.entitlements"), probe);
  sign(join(root, "App/HelperService/Helpers.entitlements"), helpers);
  const service = join(folder, "network.entitlements");
  writeFileSync(service, plist(`
    <key>com.apple.security.app-sandbox</key><true/>
    <key>com.apple.security.network.client</key><true/>
    <key>com.apple.security.temporary-exception.files.home-relative-path.read-only</key>
    <array><string>/.geometryview/run.json</string></array>
    <key>com.apple.security.temporary-exception.files.absolute-path.read-only</key>
    <array><string>${home}/run.json</string></array>`));
  sign(service, join(copy, "Contents/XPCServices/GeometryViewNetwork.xpc"));
  sign(join(root, "App/Resources/GeometryView.entitlements"), copy);
  // A catalogue on this computer, in GeometryView's own's place: a style of someone's.
  const dusk = Buffer.from(zip([
    { path: "geometryview-extension.json", text: JSON.stringify({
      schema: "geometryview.extension/1", id: "com.example.dusk", name: "Dusk", publisher: "Example", version: "1.0.0",
      description: "A dusky style.", engines: { geometryview: ">=0.10.0", api: [2] }, contributes: { styles: ["dusk.json"] } }) },
    { path: "dusk.json", text: JSON.stringify({ schema: "geometryview.style/1", name: "Dusk", base: "clay" }) },
  ]));
  catalogueServer = createServer((request, response) => {
    const base = `http://127.0.0.1:${catalogueServer.address().port}`;
    const files = { "/dusk.zip": dusk, "/lint.zip": lint, "/catalogue.json": Buffer.from(JSON.stringify({
      schema: "geometryview.catalogue/1", name: "Test catalogue", extensions: [{
        id: "com.example.dusk", name: "Dusk", publisher: "Example", description: "A dusky style.",
        versions: [{ version: "1.0.0", engines: { geometryview: ">=0.10.0" }, packages: { any: {
          url: `${base}/dusk.zip`, size: dusk.length, sha256: createHash("sha256").update(dusk).digest("hex") } } }] }, {
        id: "com.example.lint", name: "Lint", publisher: "Example", description: "Checks a design.",
        versions: [{ version: "1.0.0", engines: { geometryview: ">=0.11.0" }, permissions: { network: [], files: ["open"] },
                     packages: { any: { url: `${base}/lint.zip`, size: lint.length,
                                        sha256: createHash("sha256").update(lint).digest("hex") } } }] }] })) };
    const body = files[request.url];
    if (!body) return response.writeHead(404).end();
    // Read by the app's own store too, in WebKit, from the extensions' origin.
    response.writeHead(200, { "content-length": body.length, "access-control-allow-origin": "*" }).end(body);
  });
  await new Promise((done) => catalogueServer.listen(0, "127.0.0.1", done));
  viewer = await startViewer({
    home, runFile: true, defaultCatalogue: `http://127.0.0.1:${catalogueServer.address().port}/catalogue.json`,
    launchApp: (target) => run("open", ["-a", copy, target]),
    renderNative: nativeAvailable() ? async (path, view) => render((await importModel(path)).blob, view) : null,
  });
});

// Quits every copy of the app this test started, and waits for them to go.
async function quit() {
  try {
    execFileSync("pkill", ["-TERM", "-f", `${copy}/Contents/MacOS/GeometryView`]);
  } catch {
    // not running
  }
  await until(() => {
    try {
      execFileSync("pgrep", ["-f", `${copy}/Contents/MacOS/GeometryView`]);
      return false;
    } catch {
      return true;
    }
  }, 10_000);
}

after(async () => {
  if (!enabled) return;
  await viewer?.close();
  await new Promise((done) => (catalogueServer ? catalogueServer.close(done) : done()));
  await quit();
  execFileSync(lsregister, ["-u", copy]);
  rmSync(folder, { recursive: true, force: true });
});

test("the helpers that parse files cannot reach the network; the app can, for WebKit",
     { skip: !enabled }, async () => {
  const said = join(folder, "probe.log");
  await run("open", ["-n", "-W", "-a", copy, "--stdout", said, "--stderr", said, "--args", "--network-probe",
                     String(viewer.port)]);
  const lines = readFileSync(said, "utf8");
  assert.match(lines, /^network app: connected$/m);
  assert.match(lines, /^network helper: Operation not permitted$/m);
});

test("extensions run inside the Mac app, sandboxed, on its own hub and then on the launcher's",
     { skip: !enabled }, async () => {
  const hits = [];
  const listed = await new Promise((done) => {
    const server = createServer((request, response) => {
      hits.push(request.url);
      response.end("listed answered");
    });
    server.listen(0, "127.0.0.1", () => done(server));
  });
  // Another origin, which no extension lists: its fetch must not leave the app.
  const other = await new Promise((done) => {
    const server = createServer((request, response) => {
      hits.push(`other ${request.url}`);
      response.end();
    });
    server.listen(0, "127.0.0.1", () => done(server));
  });
  // A copy of its own, so the importer runs, through the helper service, rather than the cache.
  const fresh = join(folder, "extensions.step");
  copyFileSync(model, fresh);
  const said = join(folder, "extensions.log");
  writeFileSync(said, "");
  const text = () => readFileSync(said, "utf8");
  try {
    await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", said, "--stderr", said,
                       fresh, "--args", "--extensions-check", `http://127.0.0.1:${listed.address().port}`,
                       `http://127.0.0.1:${other.address().port}`,
                       // Its HTML panel's picture, to look at, with GEOMETRYVIEW_SHOTS a folder for it.
                       ...(process.env.GEOMETRYVIEW_SHOTS ? ["--extensions-pictures"] : [])]);
    assert.ok(await until(() => /^extensions (hover through the launcher|moved: no)/m.test(text()), 120_000),
              `the checks ran:\n${text()}`);
    const checks = JSON.parse(text().match(/^extensions checks: (.*)$/m)[1]);
    assert.deepEqual({ ...checks, parts: checks.parts > 0, trip: undefined }, {
      protocol: "2.4", surface: "mac", origin: "null", idb: "SecurityError", opfs: "SecurityError",
      other: "refused", listed: "listed answered", open: -32005, wasm: "ran", eval: "EvalError",
      nested: "undefined/undefined", parts: true, paths: 0, trip: undefined,
    });
    assert.deepEqual(hits, ["/yes"], "the network it may reach, and no other: its HTML panel's page reached none");
    // A package from a catalogue reaches no address on this computer or its network: the network
    // service refuses it, as the page does.
    const packaged = [...text().matchAll(/^extensions packaged fetch: (.*)$/gm)].map((m) => m[1]);
    assert.deepEqual(packaged, [`http://127.0.0.1:${listed.address().port}`, "https://router."].map((origin) =>
      `fetch: ${origin} is on this computer or its network: only a package you add from a folder of your own may reach it.`));
    // Its HTML panel: a card beside the view, the page in it sandboxed, talking to its extension.
    const panel = JSON.parse(/^extensions panel: (.*)$/m.exec(text())?.[1] ?? "null");
    assert.deepEqual({ ...panel, trip: undefined }, { origin: "null", rtc: "undefined", parent: "SecurityError",
                                                      fetch: "refused", open: "null", fonts: true, ink: "#231e16",
                                                      trips: 21, trip: undefined }, text());
    // No WebRTC in any frame of the web views that run extensions' code: the frame that holds the
    // panel's page, and the extensions' host.
    assert.match(text(), /^extensions panel rtc: undefined\/undefined$/m);
    assert.match(text(), /^extensions host rtc: undefined\/undefined$/m);
    const shown = JSON.parse(/^extensions panel shown: (.*)$/m.exec(text())?.[1] ?? "[]");
    assert.deepEqual(shown.map((s) => [s.id, s.sheet, s.width, s.web]).sort(),
                     [["controls", false, 286, 160], ["sheet", true, 400, 200]]);
    assert.match(text(), /^extensions panel gone$/m);
    const picture = /^extensions panel picture: (.*)$/m.exec(text())?.[1];
    if (process.env.GEOMETRYVIEW_SHOTS && picture) {
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "mac-panel.png"), Buffer.from(picture, "base64"));
    }
    process.stdout.write(`# extensions panel: a message to its page and back, median ${panel.trip} ms\n`);
    assert.match(text(), /^extensions hover: [1-9]\d* asked/m);
    assert.match(text(), /^extensions stopped: busy: It was busy for 5 seconds on end\./m);
    assert.match(text(), /^extensions moved to the launcher's hub$/m);
    assert.match(text(), /^extensions hover through the launcher: [1-9]\d* asked/m);
    assert.ok(await until(() => /^extensions (layers back|moved back: none)/m.test(text()), 20_000), text());
    assert.match(text(), /^extensions moved back to the app's own hub$/m);
    // Each hub's sessions' layers alone: none the hub before left, which nothing could clear, and
    // whose numbers the next hub's sessions would take for their own.
    assert.match(text(), /^extensions layers on the launcher's hub: c\d+:seen$/m);
    assert.match(text(), /^extensions layers back on the app's own hub: c\d+:seen$/m);
    // A package doesn't go with them: the app's own hub keeps none, so it stops, saying why.
    assert.match(text(), /^extensions packaged after leaving: stopped: It runs while GeometryView is joined to the launcher/m);
    console.log(text().split("\n").filter((line) => /^extensions (started|hover)/.test(line)).join("\n"));
  } finally {
    listed.close();
    other.close();
    await quit();
  }

  // Safe mode, as Shift held at launch makes it: no extension runs.
  writeFileSync(said, "");
  try {
    await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", said, "--stderr", said,
                       fresh, "--args", "--safe", "--extensions-check", "https://a.example", "https://b.example"]);
    assert.ok(await until(() => /^extensions failed: /m.test(text()), 120_000), text());
    assert.match(text(), /^extensions failed: Safe mode: no extension runs\.$/m);
  } finally {
    await quit();
  }
});

test("a program drives the Mac app through the launcher, and hears what happens there",
     { skip: !enabled }, async () => {
  log = join(folder, "app.log");
  await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", log, "--stderr", log,
                     "--args", "--programs-check", "press-me",
                     ...(process.env.GEOMETRYVIEW_SHOTS ? ["--extensions-pictures"] : [])]);
  assert.ok(await until(() => existsSync(log) && readFileSync(log, "utf8").includes("settings"), 30_000),
            "the app started");
  const said = () => readFileSync(log, "utf8");
  const program = await connect({ home, client: { name: "e2e", version: "1.0.0" } });
  const events = [];
  program.on("camera", (camera) => events.push({ event: "camera", at: performance.now(), camera }));
  program.on("pick", (pick) => events.push({ event: "pick", pick }));
  program.on("focus", (focus) => events.push({ event: "focus", focus }));
  program.on("hover", (hover) => events.push({ event: "hover", hover }));
  try {
    // The app joins when asked, the file reaches it as the person's do, and it is described.
    // From the temporary folder, whose real path starts /private/var, which the app's own paths
    // of it don't: the two must still be known for the same file.
    const inTemp = join(folder, basename(model));
    copyFileSync(model, inTemp);
    const described = await program.request("open", { path: inTemp, where: "app" });
    assert.equal(viewer.bridge.kind, "mac");
    assert.deepEqual(described.names, ["ple120_gearbox.step"]);
    assert.ok(described.parts > 0 && described.bodies > 0 && described.faces > 0 && described.triangles > 0);
    assert.match(described.files[0].hash, /^[0-9a-f]{32}$/);
    assert.equal(described.files[0].path, inTemp);
    assert.equal(described.files[0].document, 0);
    assert.equal(described.files[0].kind, "step");
    assert.ok(described.max[0] > described.min[0]);
    assert.ok(await until(() => said().includes("programs listed: e2e"), 5000), said());

    // Its tree, with each node's address.
    assert.equal(described.parts, 37);
    assert.equal((await program.request("structure", { max: 3 })).rows.length, 3);
    const { rows } = await program.request("structure", { filter: "housing" });
    const housing = rows.find((row) => row.name === "housing");
    assert.ok(housing.path.length >= 2 && housing.path.every((id) => /^#\d+$/.test(id)), JSON.stringify(housing));

    // A layer of its own, toning a part by its address, focused and left.
    const report = await program.request("layers.set", {
      schema: "geometryview.annotations/1", id: "review", title: "Review",
      items: [{ id: "a", title: "Housing", emphasis: [{ target: { occurrence: housing.path }, tone: "caution" }] }],
    });
    assert.equal(report.layer, "review");
    assert.equal(report.targets.ok, 1, JSON.stringify(report));
    assert.deepEqual((await program.request("layers.list")).layers.map((layer) => layer.id), ["review"]);
    await program.subscribe(["camera", "pick", "focus", "selection", "model", "style", "hover"]);
    assert.deepEqual(await program.request("focus", { layer: "review", item: "a" }), { layer: "review", item: "a" });
    assert.ok(await until(() => events.some((e) => e.event === "focus" && e.focus.item === "a"), 2000));
    // The state it starts in (2.4): describe says the focus as the focus event did, the projection
    // as camera.get does, and the look.
    const startsIn = await program.request("describe");
    assert.deepEqual(startsIn.focus, events.findLast((e) => e.event === "focus").focus);
    assert.equal(startsIn.projection, (await program.request("camera.get")).projection);
    assert.deepEqual(Object.keys(startsIn.style).filter((key) => key !== "extension").sort(), ["colour", "dark", "style"]);
    assert.deepEqual(await program.request("focus", {}), {});
    assert.ok(await until(() => events.findLast((e) => e.event === "focus")?.focus.item === undefined, 2000));
    assert.deepEqual((await program.request("describe")).focus, {});

    // Places the item gives: one at once, stepped through, and one it hasn't refused. Items stepped
    // through the program's own layer; the context set.
    const half = described.min.map((v, k) => (v + described.max[k]) / 2);
    await program.request("layers.patch", { id: "review", items: { set: [
      { id: "b", title: "Again", group: "Checks", emphasis: [{ target: { occurrence: housing.path }, tone: "note" }] },
      { id: "a", title: "Housing", emphasis: [{ target: { occurrence: housing.path }, tone: "caution" }],
        places: [{ title: "Low corner", frame: { min: described.min, max: half } }, { frame: { min: half, max: described.max } }],
        facts: [{ key: "Wall", value: "2.5 mm" }, { key: "Count", value: 3 }] }] } });
    const atPlace = (place, title) => ({ layer: "review", item: "a", place, places: 2, placement: place,
                                         placements: 2, ...(title ? { title } : {}) });
    assert.deepEqual(await program.request("focus", { layer: "review", item: "a", place: 1 }), atPlace(1, "Low corner"));
    // Its card's Copy, which the check presses: its facts, a line each, tab-separated.
    assert.ok(await until(() => said().includes("facts copied: Wall\\t2.5 mm\\nCount\\t3\\n"), 5000), said().slice(-400));
    // Then its fold control, which the check presses: the card's head alone, no facts and no Copy; and
    // pressed again, the card open, its Copy back.
    assert.ok(await until(() => said().includes("card opened"), 5000), said().slice(-400));
    const folded = said().match(/card folded: ([^\n]*)/)?.[1] ?? "";
    assert.match(folded, /\|Housing\|/, folded);
    assert.doesNotMatch(folded, /Wall|Copy|FACTS/, folded);
    assert.deepEqual(await program.request("focus.step", { by: "place" }), atPlace(2));
    assert.deepEqual(await program.request("focus.step", { by: "place", direction: -1 }), atPlace(1, "Low corner"));
    await assert.rejects(program.request("focus", { layer: "review", item: "a", place: 3 }),
                         (error) => error.code === -32602 && /no place 3/.test(error.message));
    assert.deepEqual(await program.request("focus.step", {}), { layer: "review", item: "b" });
    assert.deepEqual(await program.request("focus.step", {}), { layer: "review", item: "a" });
    assert.deepEqual(await program.request("focus.context", { context: "glass" }), {});
    await program.request("focus.context", { context: "quiet" });
    await program.request("focus", {});
    // The check passes the pointer over the second item's row, then off the list: heard as that
    // item hovered, then nothing.
    assert.ok(await until(() => said().includes("programs passed over an item"), 5000), said().slice(-400));
    // Items of no group first, then each group's under its heading; the search keeps what has it.
    assert.ok(said().includes("annotations listed: Review|Housing|# Checks|Again"), said().slice(-400));
    assert.ok(said().includes("annotations searched: Review|# Checks|Again"), said().slice(-400));
    const hovers = () => events.filter((e) => e.event === "hover").map((e) => e.hover);
    assert.ok(await until(() => hovers().some((h) => h.layer === "review" && h.item === "b") &&
                                Object.keys(hovers().at(-1)).length === 0, 2000), JSON.stringify(hovers()));
    await program.request("layers.patch", { id: "review", items: { remove: ["b"] } });

    // The camera: read, set and heard, framed.
    const camera = await program.request("camera.get");
    assert.ok(camera.viewport.width > 0 && camera.eye.length === 3);
    // Still, and orthographic, as heard, so the change timed is this one: setting the camera ends
    // the flight back from the focus, and events arrive in order.
    await program.request("camera.set", { projection: "orthographic" });
    assert.ok(await until(() => events.some((e) => e.event === "camera" && e.camera.projection === "orthographic"), 2000));
    events.length = 0;
    const asked = performance.now();
    await program.request("camera.set", { projection: "perspective" });
    assert.ok(await until(() => events.some((e) => e.event === "camera" && e.camera.projection === "perspective"), 2000));
    const heard = events.find((e) => e.event === "camera").at - asked;
    await program.request("camera.set", { projection: "orthographic" });
    await program.request("camera.frame", { box: { min: described.min, max: described.max }, from: [1, -1, 1] });

    // What lies in the middle of the clear area, at once after the camera moved there: a part, by
    // its address. Off the view, nothing.
    const view = await program.request("camera.get");
    const x = view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2;
    const y = view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2;
    const pick = await program.request("pick", { x, y });
    assert.ok(Number.isInteger(pick.part) && pick.path.length >= 2 && pick.point.length === 3, JSON.stringify(pick));
    assert.deepEqual(await program.request("pick", { x: -10, y }), {});

    // A cut, and none.
    const middle = described.min.map((low, i) => (low + described.max[i]) / 2);
    assert.deepEqual(await program.request("section", { planes: [{ point: middle, normal: [0, 0, 1] }] }), {});
    assert.deepEqual(await program.request("section", { planes: [] }), {});
    await assert.rejects(program.request("section", { planes: [{ point: [0, 0] }] }), (error) => error.code === -32602);

    // The picture the person sees, and another view of the file, drawn by gcli.
    const seen = await program.request("picture");
    const png = Buffer.from(seen.png, "base64");
    assert.equal(png.subarray(1, 4).toString(), "PNG");
    assert.deepEqual([png.readUInt32BE(16), png.readUInt32BE(20)], [seen.width, seen.height]);
    if (nativeAvailable()) {
      const top = await program.request("picture", { view: "top", width: 320, height: 200 });
      const drawn = Buffer.from(top.png, "base64");
      assert.deepEqual([drawn.readUInt32BE(16), drawn.readUInt32BE(20)], [320, 200]);
    }

    // A program on protocol 2 draws over the part in the middle: its own item to it, nothing to
    // this one; in its pictures of other views, which gcli draws, too; gone once cleared.
    const drawer = await connect({ home, client: { name: "drawer", version: "1.0.0" }, protocols: [2, 1] });
    try {
      assert.equal(drawer.welcome.protocol, "2.4");
      // The open file's bytes, as the app reads them from it.
      const onDisk = readFileSync(inTemp);
      for (const [offset, length] of [[0, 64], [onDisk.length - 10, 100]]) {
        const read = await drawer.request("files.read", { document: 0, offset, length });
        assert.equal(read.size, onDisk.length);
        assert.deepEqual(Buffer.from(read.bytes, "base64"), onDisk.subarray(offset, offset + length));
      }
      await assert.rejects(drawer.request("files.read", { document: 4 }), /no file 4 open/);
      const report = await drawer.request("draw.set", { id: "probe", items: [
        { kind: "line", anchor: "view", points: [[x - 60, y], [x + 60, y]], colour: "#ff0000", width: 8 },
        { kind: "line", points: [described.min, described.max], colour: "#ff0000", width: 6, hidden: "over" }] });
      assert.deepEqual(report, { drawing: "probe", items: 2, drawn: 2 });
      assert.ok(await until(async () => (await drawer.request("pick", { x, y })).drawing === "probe", 2000));
      assert.deepEqual(await drawer.request("pick", { x, y }), { drawing: "probe", item: 0 });
      assert.deepEqual(await program.request("pick", { x, y }), {});
      if (nativeAvailable()) {
        const plain = await program.request("picture", { view: "top", width: 320, height: 200 });
        const withDrawing = await drawer.request("picture", { view: "top", width: 320, height: 200 });
        assert.notEqual(withDrawing.png, plain.png, "gcli draws the session's drawing");
      }
      await drawer.request("draw.clear", {});
      assert.ok(await until(async () => Number.isInteger((await program.request("pick", { x, y })).part), 2000));

      // Its appearance over the part there: hidden, it isn't picked; in pictures of other views,
      // which gcli draws, coloured; cleared, it is back.
      const there = await program.request("pick", { x, y });
      assert.deepEqual(await drawer.request("appearance.set", { id: "look", items: [
        { target: { occurrence: there.path }, hidden: true }] }), { appearance: "look", items: 1, applied: 1 });
      assert.ok(await until(async () => (await program.request("pick", { x, y })).part !== there.part, 2000));
      if (nativeAvailable()) {
        const plain = await drawer.request("picture", { view: "top", width: 320, height: 200 });
        await drawer.request("appearance.set", { id: "look", items: [
          { target: { occurrence: there.path }, colour: "#ff0000" }] });
        const coloured = await drawer.request("picture", { view: "top", width: 320, height: 200 });
        assert.notEqual(coloured.png, plain.png, "gcli shows the session's appearance");
      }
      await drawer.request("appearance.clear", {});
      assert.ok(await until(async () => (await program.request("pick", { x, y })).part === there.part, 2000));

      // Geometry queries, which the app's engine answers from the bodies it maps: the model's
      // box from its points, the part there with the surface's normal, its faces and its distance
      // from the whole, which holds it.
      await assert.rejects(program.request("scene.box", { nodes: [0] }), (error) => error.code === -32601);
      const { boxes } = await drawer.request("scene.box", { nodes: [0] });
      assert.equal(boxes[0].exact, true);
      for (let k = 0; k < 3; ++k) {
        assert.ok(boxes[0].min[k] >= described.min[k] - 1e-3 && boxes[0].max[k] <= described.max[k] + 1e-3,
                  JSON.stringify({ boxes, described }));
      }
      const at = await drawer.request("scene.at", { x, y });
      assert.equal(at.part, there.part);
      assert.deepEqual(at.path, there.path);
      assert.ok(Math.abs(Math.hypot(...at.normal) - 1) < 1e-6, JSON.stringify(at));
      const { faces } = await drawer.request("scene.faces", { node: at.node });
      assert.ok(faces.length > 0 && faces.every((face) => /^#\d+$/.test(face.face) && face.area > 0));
      assert.ok(faces.every((face) => ["plane", "cylinder", "cone", "sphere", "torus", "revolution", "extrusion", "bspline", "offset", "other"].includes(face.kind)), JSON.stringify(faces));
      assert.equal((await drawer.request("scene.distance", { a: { occurrence: there.path }, b: { names: [] } })).distance, 0);

      // A mesh around the whole model, packed by the importer: what lies there, its own to it; in
      // gcli's pictures, too; cleared, the part again.
      assert.deepEqual(await drawer.request("draw.set", { id: "box", items: [
        { kind: "mesh", ...boxMesh(described.min, described.max), colour: "#2060ff" }] }),
                       { drawing: "box", items: 1, drawn: 1 });
      assert.ok(await until(async () => (await drawer.request("pick", { x, y })).drawing === "box", 5000));
      assert.deepEqual(await program.request("pick", { x, y }), {});
      if (nativeAvailable()) {
        const plain = await program.request("picture", { view: "top", width: 320, height: 200 });
        const boxed = await drawer.request("picture", { view: "top", width: 320, height: 200 });
        assert.notEqual(boxed.png, plain.png, "gcli draws the session's mesh");
      }
      await drawer.request("draw.clear", {});
      assert.ok(await until(async () => (await program.request("pick", { x, y })).part === there.part, 2000));

      // One of its items focused, a close view of its own, and a framing that turns, then back:
      // the app's engine takes each as the page's does.
      const middle = described.min.map((v, k) => (v + described.max[k]) / 2);
      const across = Math.max(...described.max.map((v, k) => v - described.min[k]));
      await drawer.request("draw.set", { id: "marks", items: [
        { kind: "line", points: [described.min, described.max], colour: "#d02020", width: 6 },
        { kind: "line", points: [[described.min[0], described.max[1], middle[2]], [described.max[0], described.min[1], middle[2]]],
          colour: "#2040d0", width: 6 }] });
      assert.deepEqual(await drawer.request("draw.focus", { drawing: "marks", item: 1, meshes: "quiet" }), {});
      assert.deepEqual(await drawer.request("draw.hover", { drawing: "marks", item: 0 }), {});
      assert.deepEqual(await drawer.request("views.set", { id: "near", at: middle, size: across / 8, letter: "B" }), {});
      const start = await drawer.request("camera.get");
      const small = { min: middle.map((v) => v - across / 20), max: middle.map((v) => v + across / 20) };
      await drawer.request("camera.frame", { box: small, turn: true });
      assert.ok(await until(async () => (await drawer.request("camera.get")).height < start.height * 0.5, 2000));
      await drawer.request("camera.back", { fly: false });
      assert.ok(await until(async () => {
        const back = await drawer.request("camera.get");
        return back.eye.every((v, k) => Math.abs(v - start.eye[k]) < 1e-6 * across);
      }, 2000));
      await drawer.request("views.clear", {});
      await drawer.request("draw.focus", {});
      await drawer.request("draw.clear", {});
    } finally {
      drawer.close();
    }
    test.diagnostic?.(`app: camera event ${heard.toFixed(1)} ms after camera.set`);
    console.log(`# app: camera event ${heard.toFixed(1)} ms after camera.set`);
  } finally {
    program.close();
  }
  // The program went: the app lists none.
  assert.ok(await until(() => said().trimEnd().endsWith("programs listed:"), 5000), said().slice(-400));

  // A program's command and panel show in the Structure card: the person's click on its toggle,
  // and the key its command was given, reach it alone.
  const checker = await connect({ home, client: { name: "checker", version: "1.0" } });
  const used = [];
  checker.on("command", (params) => used.push(params));
  try {
    const commands = await checker.request("commands.set", { commands: [
      { id: "next", title: "Next finding", key: "n", toolbar: "alert" },
      { id: "fit", title: "Fit the finding", key: "f" },
    ] });
    assert.deepEqual(commands.commands, [{ id: "next", key: "n", toolbar: "alert" },
                                         { id: "fit", refused: "GeometryView uses this key" }]);
    const panel = await checker.request("panels.set", { id: "checks", title: "Checks", rows: [
      { kind: "heading", text: "Thin walls" },
      { kind: "value", key: "Findings", value: 3 },
      { kind: "toggle", id: "thin", label: "Show thin walls", on: false },
      { kind: "choice", id: "level", label: "Show", options: ["errors", "all"], value: "all" },
      { kind: "button", id: "export", label: "Export the report" },
    ] });
    assert.equal(panel.shown, true);
    assert.ok(await until(() => said().includes("programs view: 6 controls"), 5000), said().slice(-400));
    // The toggle and the key, and the toolbar's button the check pressed as it showed.
    assert.ok(await until(() => used.length === 3, 5000), JSON.stringify(used) + said().slice(-400));
    assert.match(said(), /programs pressed the toolbar's Next finding/);
    assert.deepEqual(used.filter((u) => u.panel), [{ command: "thin", panel: "checks", value: true }]);
    assert.deepEqual(used.filter((u) => !u.panel), [{ command: "next" }, { command: "next" }]);
    assert.match(said(), /programs' keys: checker n/);
    const waited = /programs control in place after (\d+) ms/.exec(said());
    assert.ok(waited && Number(waited[1]) < 2000, said().slice(-400));
    test.diagnostic?.(`app: the panel's control was in place after ${waited[1]} ms`);
    console.log(`# app: the panel's control was in place after ${waited[1]} ms`);
  } finally {
    checker.close();
  }

  // A program that answers hover and clicks (api/2's hooks): the check moves the pointer to the
  // middle of the view and clicks there, then presses a key GeometryView doesn't use. The program is
  // asked both, with the part there, and what its answer to the click names is selected; it hears
  // the pointer and the key.
  const hooker = await connect({ home, client: { name: "hooker" }, protocols: [2] });
  const asked = { hover: [], click: [], card: [] };
  const selections = [];
  hooker.on("selection", (params) => selections.push(params.count));
  const pointer = [], keys = [];
  hooker.on("pointer", (params) => pointer.push(params));
  hooker.on("key", (params) => keys.push(params));
  hooker.handle("hook.hover", ({ under }) => {
    asked.hover.push(under);
    return {};
  });
  hooker.handle("hook.click", ({ under, shift }) => {
    asked.click.push({ under, shift });
    return under.path ? { select: [{ occurrence: under.path }] } : {};
  });
  hooker.handle("hook.card", (params) => {
    asked.card.push(params);
    return { title: "Checked", rows: [{ kind: "value", key: "Wall", value: "2.5 mm" }] };
  });
  try {
    const { min, max } = await hooker.request("describe");
    await hooker.request("camera.frame", { box: { min, max } });
    await hooker.subscribe(["selection", "pointer", "key"]);
    assert.deepEqual(await hooker.request("hooks.set", { points: ["hover", "click", "card"] }),
                     { points: { hover: "owner", click: "owner", card: "owner" } });
    assert.ok(await until(() => said().includes("programs hooked: clicked the view"), 5000), said().slice(-400));
    assert.ok(await until(() => asked.click.length === 1, 5000), `${JSON.stringify(asked)}\n${said().slice(-600)}`);
    const { under, shift } = asked.click[0];
    assert.ok(Number.isInteger(under.part) && under.path.length > 0, JSON.stringify(under));
    assert.equal(shift, false);
    assert.ok(asked.hover.some((u) => u.part === under.part), JSON.stringify(asked.hover));
    // The pointer, as it moved, pressed and let go, with the part under it; and the key.
    assert.ok(await until(() => pointer.some((p) => p.kind === "up"), 5000), JSON.stringify(pointer));
    const down = pointer.find((p) => p.kind === "down");
    assert.deepEqual([down.button, down.buttons, down.under.part], ["left", ["left"], under.part], JSON.stringify(down));
    assert.ok(pointer.some((p) => p.kind === "move"), JSON.stringify(pointer));
    assert.ok(await until(() => keys.length > 0, 5000), JSON.stringify(keys));
    assert.deepEqual(keys[0], { key: "j", modifiers: [] });
    assert.ok(await until(() => selections.at(-1) >= 1, 5000), JSON.stringify(selections));
    // The card is asked about what that selected, each placed.
    assert.ok(await until(() => asked.card.some((c) => c.selection.selected[0]?.path?.length > 0), 5000),
              JSON.stringify(asked.card));
    assert.ok(await until(() => said().includes("detail card: HOOKER|Checked|Wall|2.5 mm"), 5000), said().slice(-400));
  } finally {
    hooker.close();
  }

  // A package's styles: the look card lists them, and the one the person chooses is drawn, as
  // programs hear; its package gone, the look is drawn in its base again.
  const styler = await connect({ home, client: { name: "styler", version: "1.0.0" } });
  const styles = [];
  styler.on("style", (style) => styles.push(style));
  const stylesId = "com.aalok.geometryview.styles";
  const simulationId = "com.aalok.geometryview.simulation";
  try {
    await styler.subscribe(["style"]);
    // What the person sees: pictures of other sizes are drawn by gcli, in the launcher.
    const plain = (await styler.request("picture")).png;
    viewer.packages.add(join(root, "Docs/api/examples/extensions/styles"));
    assert.ok(await until(() => said().includes("styles listed: Sepia print|Night studio"), 10_000), said().slice(-400));
    assert.ok(await until(() => styles.some((s) => s.extension === `${stylesId}/styles/night-studio.json`), 5000),
              JSON.stringify(styles));
    assert.deepEqual(styles.at(-1), { style: "night studio", colour: styles.at(-1).colour, dark: true,
                                      extension: `${stylesId}/styles/night-studio.json` });
    assert.deepEqual((await styler.request("describe")).style, styles.at(-1), "describe says the look as the event did");
    const night = (await styler.request("picture")).png;
    assert.notEqual(night, plain);
    if (process.env.GEOMETRYVIEW_SHOTS) {
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "mac-style-night.png"), Buffer.from(night, "base64"));
    }
    viewer.packages.remove(stylesId);
    assert.ok(await until(() => /^styles listed: ?$/m.test(said()), 10_000),
              said().slice(-400));
    assert.ok(await until(() => styles.at(-1)?.style === "studio" && !styles.at(-1).extension, 5000),
              JSON.stringify(styles));

    // A package with code inside: the app runs it, on the launcher's hub, where its command is
    // listed; removed, it stops.
    const titles = async () => (await styler.request("commands.list")).commands.map((c) => c.title);
    viewer.packages.add(join(root, "Docs/api/examples/extensions/simulation"));
    let listed = [];
    assert.ok(await until(async () => (listed = await titles()).includes("Show the simulation's controls"), 20_000),
              `${JSON.stringify(listed)}\n${said().slice(-600)}`);
    viewer.packages.remove(simulationId);
    assert.ok(await until(async () => !(listed = await titles()).includes("Show the simulation's controls"), 10_000),
              JSON.stringify(listed));
  } finally {
    viewer.packages.remove(stylesId);
    viewer.packages.remove(simulationId);
    styler.close();
  }

  // An AI app proposes a package: the app shows the install sheet in its Extensions page, which the
  // person reads, and presses Install on (the check does, as a person would); the app takes it to
  // the launcher, which installs it, and the look card lists its style.
  const proposer = await connect({ home, client: { name: "proposer", version: "1.0.0" } });
  try {
    assert.deepEqual(await proposer.request("extensions.propose", { id: "com.example.dusk" }),
                     { installed: true, version: "1.0.0", name: "Dusk" });
    const sheet = said().match(/^extensions sheet: Install .*$/m)?.[0] ?? said().slice(-600);
    assert.match(sheet, /Install Dusk 1\.0\.0\? \| An AI app proposed this/);
    assert.match(sheet, /From \| Test catalogue/);
    assert.doesNotMatch(sheet, /Not checked/); // the default catalogue's place, here this test's
    // Another publisher's, in it: listed, its code not reviewed.
    assert.match(sheet, /Listed by GeometryView: its files are checked, its code isn't reviewed\./);
    assert.match(sheet, /Adds 1 style/);
    assert.equal(viewer.packages.get("com.example.dusk").catalogue, viewer.catalogues.urls()[0]);
    assert.ok(await until(() => said().includes("styles listed: Dusk"), 10_000), said().slice(-400));
    const picture = /^extensions sheet picture: (.*)$/m.exec(said())?.[1];
    if (process.env.GEOMETRYVIEW_SHOTS && picture) {
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "mac-extensions-sheet.png"), Buffer.from(picture, "base64"));
    }
  } finally {
    viewer.packages.remove("com.example.dusk");
    proposer.close();
  }

  // The person presses Disconnect beside a program in the masthead: the launcher lets it go.
  const pressed = await connect({ home, client: { name: "press-me", version: "1.0.0" } });
  const gone = new Promise((done) => { pressed.onclose = done; });
  assert.ok(await until(() => said().includes("programs pressed Disconnect: press-me"), 5000), said().slice(-400));
  await Promise.race([gone, new Promise((_, fail) => setTimeout(() => fail(new Error("not disconnected")), 5000))]);
  assert.ok(await until(() => said().trimEnd().endsWith("programs listed:"), 5000), said().slice(-400));
});

// What answers at a run.json's port but isn't a launcher of this app's: one from before the app
// proved the token (it wants the token itself), or one that doesn't hold the token run.json has.
// Each keeps what it heard.
async function notTheLauncher(answer) {
  const heard = [];
  const server = createServer();
  server.on("upgrade", (request, socket) => {
    const connection = acceptWebSocket(request, socket);
    if (!connection) return;
    connection.onmessage = (text) => {
      heard.push(text);
      const id = JSON.parse(text).id ?? null;
      connection.send(JSON.stringify(answer === "older"
        ? { jsonrpc: "2.0", id, error: { code: -32001, message: "Say hello first, with the token." } }
        : { jsonrpc: "2.0", id, result: { proof: "0".repeat(64), challenge: "1".repeat(64) } }));
      if (answer === "older") connection.close(1008);
    };
    connection.onclose = () => {};
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  return { heard, port: server.address().port, close: () => new Promise((done) => server.close(done)) };
}

test("the Mac app joins a launcher by itself once a file is open, one that starts later too", { skip: !enabled }, async () => {
  // No launcher at first: the app opens its file on its own hub, and says so quietly.
  await viewer.close();
  const said = join(folder, "join.log");
  writeFileSync(said, "");
  const text = () => readFileSync(said, "utf8");
  const fresh = join(folder, "join.step");
  copyFileSync(model, fresh);
  const older = await notTheLauncher("older");
  const other = await notTheLauncher("other");
  const token = "a".repeat(32);
  try {
    await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", said, "--stderr", said,
                       fresh, "--args", "--join-check"]);
    assert.ok(await until(() => /^programs could not join: GeometryView isn't running/m.test(text()), 60_000), text());
    // A launcher from before the app proved the token: the app doesn't join it, and says why.
    let gone = writeRunFile(home, { port: older.port, token, version: "0.13.1" });
    assert.ok(await until(() => /^programs could not join: GeometryView's launcher here is older than this app/m.test(text()),
                          15_000), text());
    gone();
    // What answers at run.json's port without the token: not joined either, and the app never
    // proves the token to it.
    gone = writeRunFile(home, { port: other.port, token, version: "0.13.1" });
    assert.ok(await until(() => /^programs could not join: What answers on port \d+ didn't prove it holds the token/m.test(text()),
                          15_000), text());
    gone();
    const heard = [...older.heard, ...other.heard];
    assert.ok(heard.length >= 2, heard.join("\n"));
    for (const hello of heard.map((h) => JSON.parse(h))) {
      assert.deepEqual(Object.keys(hello.params).sort(), ["challenge", "viewer"], "a challenge, and nothing of the token");
    }
    assert.ok(!heard.some((h) => h.includes(token)));
    // A launcher starts: the app, told by its network service, joins it, and is its viewer.
    viewer = await startViewer({ home, runFile: true });
    assert.ok(await until(() => /^programs joined$/m.test(text()), 15_000), text());
    assert.ok(await until(() => viewer.bridge.kind === "mac", 5000));
    const program = await connect({ home, client: { name: "joined" } });
    assert.deepEqual((await program.request("describe")).names, ["join.step"]);
    program.close();
  } finally {
    await quit();
    await older.close();
    await other.close();
  }
});

test("the Mac app keeps its own extensions where no launcher runs, and runs them again as it opens", { skip: !enabled }, async () => {
  await viewer?.close();
  viewer = null;
  const said = join(folder, "store.log");
  const text = () => readFileSync(said, "utf8");
  const catalogue = `http://127.0.0.1:${catalogueServer.address().port}/catalogue.json`;
  writeFileSync(said, "");
  try {
    // Its Extensions page, with no launcher, installs Dusk from a catalogue into the app's own store.
    await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", said, "--stderr", said,
                       "--args", "--store-check", catalogue]);
    assert.ok(await until(() => /^store check: installed/m.test(text()), 90_000), text());
    assert.match(text(), /^store check: emptied$/m);
    assert.match(text(), /^store check: installed true$/m, text());
    assert.match(text(), /^extensions sheet: .*Adds 1 style/m);
    assert.ok(await until(() => /^styles listed: Dusk$/m.test(text()), 20_000), text());
  } finally {
    await quit();
  }
  // Opened again: the store kept it, and its style is listed again.
  writeFileSync(said, "");
  try {
    await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", said, "--stderr", said,
                       "--args", "--store-check"]);
    assert.ok(await until(() => /^styles listed: Dusk$/m.test(text()), 60_000), text());
  } finally {
    await quit();
  }
});

test("the Mac app's Run button: a package's program, from a catalogue, starts as the person presses its Run, " +
     "on a launcher that starts after the app and on one already running", { skip: !enabled }, async () => {
  await viewer?.close();
  viewer = null;
  const id = "com.example.lint";
  const stored = join(home, "storage", `${id}.json`);
  const kept = () => {
    try {
      return JSON.parse(readFileSync(stored, "utf8"));
    } catch {
      return null;
    }
  };
  const said = join(folder, "run.log");
  const text = () => readFileSync(said, "utf8");
  // Installed from a catalogue, as the person's Install does: nothing runs yet.
  viewer = await startViewer({ home, runFile: true,
                               defaultCatalogue: `http://127.0.0.1:${catalogueServer.address().port}/catalogue.json` });
  const { ticket } = await viewer.catalogues.prepare({ id });
  await viewer.catalogues.install(ticket);
  assert.equal(viewer.runner.list().find((p) => p.id === id).state, "stopped");
  await viewer.close();
  viewer = null;
  for (const order of ["later", "running"]) {
    writeFileSync(said, "");
    rmSync(stored, { force: true });
    const fresh = join(folder, `run-${order}.step`);
    copyFileSync(model, fresh);
    try {
      if (order === "running") viewer = await startViewer({ home, runFile: true });
      await run("open", ["-n", "-a", copy, "--env", `GEOMETRYVIEW_HOME=${home}`, "--stdout", said, "--stderr", said,
                         fresh, "--args", "--join-check"]);
      if (order === "later") {
        assert.ok(await until(() => /^programs could not join/m.test(text()), 60_000), text());
        viewer = await startViewer({ home, runFile: true });
      }
      // Joined, its Run shows with the STEP file open; the check presses it, as the person would.
      assert.ok(await until(() => /^programs joined$/m.test(text()), 60_000), `${order}: ${text()}`);
      assert.ok(await until(() => /^programs pressed the toolbar's Run the linter$/m.test(text()), 30_000), `${order}: ${text()}`);
      // Its program starts, is given the command, reads the file the app holds, and draws.
      assert.ok(await until(() => kept()?.drawn, 30_000), `${order}: ${JSON.stringify(viewer.runner.list())} ${text().slice(-600)}`);
      assert.equal(kept().header, "ISO-10303-21");
      assert.equal(kept().drawn.items, 1, JSON.stringify(kept()));
      assert.equal(viewer.runner.list().find((p) => p.id === id).state, "running");
      await viewer.runner.stop(id);
    } finally {
      await quit();
      await viewer?.close();
      viewer = null;
    }
  }
});
