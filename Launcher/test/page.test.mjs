// The whole chain the AI tools use where there is no native engine: the launcher's server, the
// viewer's page in a browser, and the bridge between them, opening a model and drawing a picture.
// It needs Chrome and WebGPU, so it runs only with GEOMETRYVIEW_E2E=1. GEOMETRYVIEW_CHROME names
// another browser and GEOMETRYVIEW_CHROME_FLAGS adds flags, as on Linux without a GPU;
// GEOMETRYVIEW_E2E_PICTURE saves the picture drawn.

import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import { createServer } from "node:http";
import { copyFileSync, existsSync, mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { stat } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, extname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { connect } from "../client/index.mjs";
import { STYLES } from "../src/view.mjs";
import { startViewer, viewerMounts } from "../src/web.mjs";
import { boxMesh } from "./box-mesh.mjs";
import { lintAsks } from "./linter-asks.mjs";
import { zip, zipFolder } from "./zip-writer.mjs";

const chromePath = process.env.GEOMETRYVIEW_CHROME ?? {
  darwin: "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
  win32: "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
  linux: "/usr/bin/google-chrome",
}[process.platform];
const chromeFlags = (process.env.GEOMETRYVIEW_CHROME_FLAGS ?? "").split(" ").filter(Boolean);
// The gearbox, from the repository's test-models folder (see mcp.test.mjs) or GEOMETRYVIEW_FIXTURES.
const fixtures = process.env.GEOMETRYVIEW_FIXTURES ??
                 fileURLToPath(new URL("../../test-models/", import.meta.url));
const model = join(fixtures, "models/ple120_gearbox.step");
const enabled = process.env.GEOMETRYVIEW_E2E === "1" && existsSync(chromePath) && existsSync(model);

let viewer, chrome, profile, launcherHome, catalogues;

// An example package's manifest, as Docs/api/examples/extensions has it.
const exampleManifest = (folder) => JSON.parse(readFileSync(
  new URL(`../../Docs/api/examples/extensions/${folder}/geometryview-extension.json`, import.meta.url), "utf8"));

// Catalogues on this computer, as GeometryView's own and another's, which pages read across
// origins: the examples as packages, and a style of someone else's.
async function serveCatalogues() {
  const files = {};
  const server = createServer((request, response) => {
    const body = files[new URL(request.url, "http://x").pathname];
    const headers = { "access-control-allow-origin": "*" };
    if (body === undefined) return response.writeHead(404, headers).end();
    response.writeHead(200, { ...headers, "content-length": body.length }).end(body);
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  const base = `http://127.0.0.1:${server.address().port}`;
  const examples = fileURLToPath(new URL("../../Docs/api/examples/extensions/", import.meta.url));
  const entryOf = (folder, bytes) => {
    const manifest = JSON.parse(readFileSync(join(folder, "geometryview-extension.json"), "utf8"));
    files[`/${manifest.id}.zip`] = Buffer.from(bytes);
    return { id: manifest.id, name: manifest.name, publisher: manifest.publisher, description: manifest.description,
             ...(manifest.homepage ? { homepage: manifest.homepage } : {}), // as Tools/catalogue.mjs keeps it
             versions: [{ version: manifest.version, engines: manifest.engines, permissions: manifest.permissions ?? {},
                          packages: { any: { url: `${base}/${manifest.id}.zip`, size: bytes.length,
                                             sha256: createHash("sha256").update(bytes).digest("hex") } } }] };
  };
  const catalogue = (name, entries) => Buffer.from(JSON.stringify({ schema: "geometryview.catalogue/1", name, extensions: entries }));
  // A linter, as glint ships: its program a file of its package, started when the person presses
  // its Run, which shows while a STEP file is open; it reads the file and draws on the model.
  const lint = zip([
    { path: "geometryview-extension.json", text: JSON.stringify({
      schema: "geometryview.extension/1", id: "com.example.lint", name: "Lint", publisher: "Someone", version: "1.0.0",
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
  ]);
  files["/com.example.lint.zip"] = Buffer.from(lint);
  // Code inside and a program; and a program for one platform alone.
  const both = zip([
    { path: "geometryview-extension.json", text: JSON.stringify({
      schema: "geometryview.extension/1", id: "com.example.both", name: "Both", publisher: "Someone", version: "1.0.0",
      description: "Inside and out.", engines: { geometryview: ">=0.11.0", api: [2] }, inside: { module: "main.mjs" },
      outside: { any: { command: "node", args: ["main.mjs"], start: "asked" } } }) },
    { path: "main.mjs", text: "export function activate() {}" },
  ]);
  files["/com.example.both.zip"] = Buffer.from(both);
  const listedOf = (id, name, bytes, platform = "any") => ({ id, name, publisher: "Someone", description: "Runs.",
    versions: [{ version: "1.0.0", engines: { geometryview: ">=0.11.0" },
                 packages: { [platform]: { url: `${base}/${id}.zip`, size: bytes.length,
                                           sha256: createHash("sha256").update(bytes).digest("hex") } } }] });
  files["/default.json"] = catalogue("GeometryView examples", [
    entryOf(join(examples, "styles"), zipFolder(join(examples, "styles"))),
    entryOf(join(examples, "simulation"), zipFolder(join(examples, "simulation"))),
    listedOf("com.example.both", "Both", both),
    listedOf("com.example.native", "Native", both, "darwin-arm64"),
    { id: "com.example.lint", name: "Lint", publisher: "Someone", description: "Checks a design.",
      versions: [{ version: "1.0.0", engines: { geometryview: ">=0.11.0" }, permissions: { network: [], files: ["open"] },
                   packages: { any: { url: `${base}/com.example.lint.zip`, size: lint.length,
                                      sha256: createHash("sha256").update(lint).digest("hex") } } }] },
  ]);
  const dusk = zip([
    { path: "geometryview-extension.json", text: JSON.stringify({
      schema: "geometryview.extension/1", id: "com.example.dusk", name: "Dusk", publisher: "Someone", version: "1.0.0",
      description: "A dusky style.", engines: { geometryview: ">=0.10.0", api: [2] }, contributes: { styles: ["dusk.json"] } }) },
    { path: "dusk.json", text: JSON.stringify({ schema: "geometryview.style/1", name: "Dusk", base: "clay",
                                                sheet: { colour: "#2A2630" } }) },
  ]);
  files["/com.example.dusk.zip"] = Buffer.from(dusk);
  files["/theirs.json"] = catalogue("Someone's", [{
    id: "com.example.dusk", name: "Dusk", publisher: "Someone", description: "A dusky style.",
    versions: [{ version: "1.0.0", engines: { geometryview: ">=0.10.0" },
                 packages: { any: { url: `${base}/com.example.dusk.zip`, size: dusk.length,
                                    sha256: createHash("sha256").update(dusk).digest("hex") } } }] }]);
  return { base, default: `${base}/default.json`, theirs: `${base}/theirs.json`,
           close: () => new Promise((done) => server.close(done)) };
}

before(async () => {
  if (!enabled) return;
  // A launcher of the person's, in a home of its own: it runs packages added to it.
  launcherHome = mkdtempSync(join(tmpdir(), "geometry-e2e-home-"));
  catalogues = await serveCatalogues();
  viewer = await startViewer({ home: launcherHome, runFile: true, defaultCatalogue: catalogues.default });
  profile = mkdtempSync(join(tmpdir(), "geometry-e2e-"));
  chrome = spawn(chromePath, ["--headless=new", "--enable-unsafe-webgpu", `--user-data-dir=${profile}`,
                              "--remote-debugging-port=0", "--window-size=1400,900", ...chromeFlags, viewer.url],
                 { stdio: "ignore" });
  await viewer.bridge.page(30_000);
});

after(async () => {
  if (chrome) {
    const exited = new Promise((resolve) => chrome.once("exit", resolve));
    chrome.kill();
    await exited;
  }
  await viewer?.close();
  await catalogues?.close();
  if (profile) rmSync(profile, { recursive: true, force: true });
  if (launcherHome) rmSync(launcherHome, { recursive: true, force: true });
});

test("the page opens a STEP file, lists it and pictures it", { skip: !enabled }, async () => {
  const info = await stat(model);
  const described = await viewer.bridge.request("open", {
    url: viewer.grant(model), name: basename(model), lastModified: info.mtimeMs,
  });
  assert.equal(described.parts, 37);
  assert.equal(described.bodies, 89);
  // Every segment arrived, the last ones too, written as the import finished.
  assert.equal(described.triangles, 116_024, JSON.stringify(described));

  const nodes = await viewer.bridge.request("structure", {});
  assert.ok(nodes.some((node) => node.name === "housing" && node.kind === "assembly"));
  // Each with the file's id for what placed it, as gcli tree gives it.
  assert.ok(nodes.every((node) => node.sourceId > 0));

  // Measured as MCP's measure_model asks the page, where there is no native engine: the box and
  // a distance, as gcli measure gives them for the same file.
  const near = (actual, expected) => assert.ok(Math.abs(actual - expected) < 1e-3, `${actual} vs ${expected}`);
  const { boxes } = await viewer.bridge.request("scene.query", { method: "scene.box", params: { nodes: [0] } });
  assert.equal(boxes[0].exact, true);
  [-72.47531, -72.47531, -176.5].forEach((value, k) => near(boxes[0].min[k], value));
  [72.47531, 72.47531, 55].forEach((value, k) => near(boxes[0].max[k], value));
  const root = nodes[0].name;
  const apart = await viewer.bridge.request("scene.query", {
    method: "scene.distance", params: { a: { names: [root, "stage1"] }, b: { names: [root, "stage3"] } },
  });
  near(apart.distance, 27.75);

  // An annotation layer names the housing by its path of ids, and a part that is not there; the
  // engine in the page resolves both and reports.
  const housing = nodes.findIndex((node) => node.name === "housing");
  const path = [];
  for (let n = housing; n >= 0 && n < nodes.length; n = nodes[n].parent) path.unshift(`#${nodes[n].sourceId}`);
  const report = await viewer.bridge.request("annotations", { text: JSON.stringify({
    schema: "geometryview.annotations/1", id: "check", title: "Check",
    model: { name: basename(model) },
    items: [{ id: "a", title: "Housing", emphasis: [
      { target: { occurrence: path }, tone: "caution" },
      { target: { part: "#999999999" }, tone: "note" },
    ] }],
  }) });
  assert.equal(report.layer, "check");
  assert.equal(report.stale, false);
  assert.deepEqual(report.targets, { ok: 1, missing: 1, ambiguous: 0, stale: 0, unsupported: 0 });
  assert.equal(report.problems[0].emphasis, 1);
  const refused = await viewer.bridge.request("annotations", { text: "{}" });
  assert.match(refused.refused, /no schema|not a layer/);

  // Two faces of a body, as its solid's shell lists them in the file. The page keeps face records
  // only on the GPU, so it reads them again from the cache file the import kept, and reports then.
  const step = readFileSync(model, "latin1");
  const body = nodes.findIndex((node) => node.kind === "body");
  const solid = new RegExp(`#${nodes[body].sourceId} *= *MANIFOLD_SOLID_BREP\\('[^']*', *#(\\d+)\\)`).exec(step);
  const shell = new RegExp(`#${solid[1]} *= *CLOSED_SHELL\\('[^']*', *\\(([^)]*)\\)`).exec(step);
  const faces = shell[1].split(",").map((face) => face.trim()).slice(0, 2);
  const bodyPath = [];
  for (let n = body; n >= 0 && n < nodes.length; n = nodes[n].parent) bodyPath.unshift(`#${nodes[n].sourceId}`);
  const faceReport = await viewer.bridge.request("annotations", { text: JSON.stringify({
    schema: "geometryview.annotations/1", id: "faces", title: "Faces",
    items: [{ id: "f", title: "Two faces", emphasis: [
      { target: { occurrence: bodyPath, faces }, tone: "critical" },
      { target: { occurrence: bodyPath, faces: ["#999999999"] }, tone: "note" },
    ] }],
  }) });
  assert.deepEqual(faceReport.targets, { ok: 1, missing: 1, ambiguous: 0, stale: 0, unsupported: 0 },
                   JSON.stringify(faceReport));
  assert.equal(faceReport.unreadFaces, undefined);
  assert.deepEqual(faceReport.problems[0].faces, ["#999999999"]);

  const picture = await viewer.bridge.request("render", {
    azimuth: 0, elevation: 0, style: 1, width: 400, height: 300,
    section: [{ axis: "x", at: 0.5 }],
  });
  const png = Buffer.from(picture.png, "base64");
  const keep = process.env.GEOMETRYVIEW_E2E_PICTURE;
  if (keep) writeFileSync(keep, png);
  assert.equal(png.subarray(1, 4).toString(), "PNG");
  assert.equal(png.readUInt32BE(16), 400);
  assert.equal(png.readUInt32BE(20), 300);

  // The same picture with each triangle's sides drawn differs from it, where the same picture
  // drawn again does not.
  const again = await viewer.bridge.request("render", {
    azimuth: 0, elevation: 0, style: 1, width: 400, height: 300,
    section: [{ axis: "x", at: 0.5 }],
  });
  assert.equal(again.png, picture.png);
  const lined = await viewer.bridge.request("render", {
    azimuth: 0, elevation: 0, style: 1, width: 400, height: 300,
    section: [{ axis: "x", at: 0.5 }], triangles: true,
  });
  assert.notEqual(lined.png, picture.png);

  // open_in_viewer's way: the triangles shown in the page, as asked.
  const shown = await viewer.bridge.request("show", { triangles: true });
  assert.equal(shown.parts, 37);

  // A picture focused on the housing, the rest as glass, framed as the live view frames a focus:
  // not the picture unfocused, and the same when drawn again.
  const layer = JSON.stringify({
    schema: "geometryview.annotations/1", id: "focus", title: "Focus",
    items: [{ id: "housing", title: "Housing", emphasis: [{ target: { occurrence: path }, tone: "critical" }] }],
  });
  const unfocused = await viewer.bridge.request("render", {
    azimuth: 30, elevation: 20, style: 1, width: 400, height: 300, triangles: false,
  });
  const focusedPicture = await viewer.bridge.request("render", {
    azimuth: 30, elevation: 20, style: 1, width: 400, height: 300,
    annotations: layer, focus: "housing", context: "glass",
  });
  assert.deepEqual(focusedPicture.annotations.targets, { ok: 1, missing: 0, ambiguous: 0, stale: 0, unsupported: 0 });
  assert.notEqual(focusedPicture.png, unfocused.png);
  const focusedAgain = await viewer.bridge.request("render", {
    azimuth: 30, elevation: 20, style: 1, width: 400, height: 300,
    annotations: layer, focus: "housing", context: "glass",
  });
  assert.equal(focusedAgain.png, focusedPicture.png);
  // The next picture without a focus is the person's view again, as before it.
  const after = await viewer.bridge.request("render", {
    azimuth: 30, elevation: 20, style: 1, width: 400, height: 300, triangles: false,
  });
  assert.notEqual(after.png, focusedPicture.png);

  // Cut by a plane at any angle.
  const cut = await viewer.bridge.request("render", {
    azimuth: 30, elevation: 20, style: 1, width: 400, height: 300,
    planes: [{ point: [0, 0, 0], normal: [1, 1, 0] }],
  });
  assert.notEqual(cut.png, after.png);

  // A focus needs its layer, and an item the layer has; open_in_viewer's way focuses too.
  await assert.rejects(viewer.bridge.request("render", { focus: "housing" }), /needs an annotation layer/);
  await assert.rejects(viewer.bridge.request("render", { annotations: layer, focus: "nope" }), /no item nope/);
  const focusedShow = await viewer.bridge.request("show", { annotations: layer, focus: "housing" });
  assert.equal(focusedShow.annotations.layer, "focus");
  // One whose id is in the form a program's layers take shows as a file's own, and is focused so.
  const asFile = layer.replace('"id":"focus"', '"id":"c1:focus"');
  const focusedFile = await viewer.bridge.request("show", { annotations: asFile, focus: "housing" });
  assert.equal(focusedFile.annotations.layer, "file-c1:focus");

  await assert.rejects(viewer.bridge.request("render", { isolate: ["no such part"] }),
                       /No part's name contains/);
});

// The page itself, over the DevTools protocol, for what only a person does: clicks and keys.
// The page the launcher opened, or, with `open`, a new tab at that URL; or, with `frame`, the frame
// of another origin whose address starts so, which its page can't read.
async function devtools({ open, frame } = {}) {
  let port;
  for (let i = 0; i < 50 && !port; ++i) {
    try {
      port = readFileSync(join(profile, "DevToolsActivePort"), "utf8").split("\n")[0];
    } catch {
      await new Promise((done) => setTimeout(done, 100));
    }
  }
  let target = open
    ? await fetch(`http://127.0.0.1:${port}/json/new?${encodeURIComponent(open)}`, { method: "PUT" }).then((r) => r.json())
    : null;
  for (let i = 0; i < 100 && !target; ++i) {
    target = (await fetch(`http://127.0.0.1:${port}/json/list`).then((r) => r.json()))
      .find((t) => (frame ? t.type === "iframe" && t.url.startsWith(frame) : t.type === "page" && t.url.startsWith(viewer.url)));
    if (!target) await new Promise((done) => setTimeout(done, 100));
  }
  const socket = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((done, fail) => { socket.onopen = done; socket.onerror = fail; });
  let next = 1;
  const pending = new Map();
  socket.onmessage = ({ data }) => {
    const message = JSON.parse(data);
    pending.get(message.id)?.(message);
    pending.delete(message.id);
  };
  const send = (method, params = {}) => new Promise((done) => {
    const id = next++;
    pending.set(id, done);
    socket.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async (expression) => {
    const answer = await send("Runtime.evaluate", { expression, returnByValue: true, awaitPromise: true });
    if (answer.result?.exceptionDetails) throw new Error(answer.result.exceptionDetails.exception?.description);
    return answer.result?.result?.value;
  };
  // Waits for `expression` to hold, and gives what it last was.
  const until = async (expression) => {
    let value;
    for (let i = 0; i < 100; ++i) {
      value = await evaluate(expression);
      if (value) return value;
      await new Promise((done) => setTimeout(done, 50));
    }
    return value;
  };
  const key = async (key, code) => {
    for (const type of ["keyDown", "keyUp"]) {
      await send("Input.dispatchKeyEvent", { type, key, code, text: type === "keyDown" ? key : undefined,
                                             modifiers: /[{}]/.test(key) ? 8 : 0 });
    }
  };
  // A click as a person makes one, at (x, y) in the page's points.
  const click = async (x, y) => {
    for (const type of ["mouseMoved", "mousePressed", "mouseReleased"]) {
      await send("Input.dispatchMouseEvent", { type, x, y, button: "left", buttons: type === "mousePressed" ? 1 : 0,
                                               clickCount: 1 });
    }
  };
  // The pointer moved to (x, y), with no button down.
  const move = (x, y) => send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, buttons: 0 });
  const close = async () => {
    socket.close();
    if (open) await fetch(`http://127.0.0.1:${port}/json/close/${target.id}`).catch(() => {});
  };
  // What the page shows, as a PNG.
  const screenshot = async () => Buffer.from((await send("Page.captureScreenshot", { format: "png" })).result.data, "base64");
  return { evaluate, until, key, click, move, close, screenshot };
}

test("the Annotations card lists the layers, focuses, hides and steps through them", { skip: !enabled }, async () => {
  const page = await devtools();
  try {
    const nodes = await viewer.bridge.request("structure", {});
    const pathOf = (index) => {
      const path = [];
      for (let n = index; n >= 0 && n < nodes.length; n = nodes[n].parent) path.unshift(`#${nodes[n].sourceId}`);
      return path;
    };
    const parts = nodes.map((node, index) => (node.kind === "part" ? index : -1)).filter((index) => index >= 0);
    // An item naming two placed parts steps between them; one naming nothing there is marked.
    await page.evaluate("geometryView.clearAnnotations()");
    await page.evaluate(`geometryView.setAnnotations(${JSON.stringify(JSON.stringify({
      schema: "geometryview.annotations/1", id: "card", title: "Card",
      items: [
        { id: "two", title: "Two parts", emphasis: [
          { target: { occurrence: pathOf(parts[0]) }, tone: "caution" },
          { target: { occurrence: pathOf(parts[1]) }, tone: "caution" }] },
        { id: "one", title: "One part", tone: "critical",
          emphasis: [{ target: { occurrence: pathOf(parts[2]) }, tone: "critical" }] },
        { id: "gone", title: "Gone", emphasis: [{ target: { names: ["nothing here"] }, tone: "note" }] },
      ],
    }))})`);
    const rows = `[...document.querySelectorAll(".tree.notes:not([hidden]) .row")]`;
    assert.equal(await page.until(`${rows}.length === 4`), true);
    assert.equal(await page.evaluate(`document.querySelector(".structure .modes .on").textContent`), "Annotations");
    assert.deepEqual(await page.evaluate(`${rows}.map((r) => r.querySelector(".name").textContent)`),
                     ["Card", "Two parts", "One part", "Gone"]);
    // Each item's mark in its tone's colour; the one whose target is not there says so.
    assert.equal(await page.evaluate(`${rows}.slice(1).every((r) => r.querySelector(".tone").style.backgroundColor)`), true);
    assert.deepEqual(await page.evaluate(`${rows}.map((r) => !!r.querySelector(".mark.problem"))`),
                     [false, false, false, true]);

    // ] focuses the first item, } frames each place it names in turn, and a click on it leaves it.
    // The focused item's card follows, and goes with the focus.
    const selected = `document.querySelector(".tree.notes .row.selected")?.querySelector(".name").textContent`;
    const count = `document.querySelector(".tree.notes .row.selected .count")?.textContent`;
    const card = `(() => { const c = document.querySelector(".card.detail"); return c.hidden ? "" : [...c.querySelectorAll(".detail-content .g-text")].map((n) => n.textContent).join("|"); })()`;
    assert.equal(await page.evaluate(card), "");
    await page.key("]", "BracketRight");
    assert.equal(await page.until(`${selected} === "Two parts"`), true);
    assert.equal(await page.until(`${card}.startsWith("1 OF 3|CAUTION \u00b7 CARD|Two parts|TONES|")`), true);
    await page.key("}", "BracketRight");
    assert.equal(await page.until(`${count} === "1 of 2"`), true);
    assert.equal(await page.until(`${card}.includes("|Placement 1 of 2|")`), true);
    await page.key("}", "BracketRight");
    assert.equal(await page.until(`${count} === "2 of 2"`), true);
    await page.key("{", "BracketLeft");
    assert.equal(await page.until(`${count} === "1 of 2"`), true);
    await page.key("]", "BracketRight");
    assert.equal(await page.until(`${selected} === "One part"`), true);
    assert.equal(await page.until(`${card}.startsWith("2 OF 3|CRITICAL \u00b7 CARD|One part|")`), true);
    // Within the card's width, at the selection card's place.
    assert.deepEqual(await page.evaluate(`(() => { const c = document.querySelector(".card.detail").getBoundingClientRect(); return [Math.round(c.width), Math.round(innerWidth - c.right)]; })()`), [286, 18]);
    await page.evaluate(`document.querySelector(".tree.notes .row.selected").click()`);
    assert.equal(await page.until(`!document.querySelector(".tree.notes .row.selected")`), true);
    assert.equal(await page.until(`${card} === ""`), true);
    await page.evaluate(`${rows}[1].click()`);
    assert.equal(await page.until(`${selected} === "Two parts"`), true);

    // The eye hides the layer: its focus ends, and its items can't be focused until it shows again.
    await page.evaluate(`document.querySelector(".tree.notes .row.layer .rowbutton").click()`);
    assert.equal(await page.until(`${rows}[0].classList.contains("hidden-node") && !document.querySelector(".tree.notes .row.selected")`), true);
    await page.key("]", "BracketRight");
    await page.evaluate(`${rows}[2].click()`);
    await new Promise((done) => setTimeout(done, 300));
    assert.equal(await page.evaluate(`!document.querySelector(".tree.notes .row.selected")`), true);
    await page.evaluate(`document.querySelector(".tree.notes .row.layer .rowbutton").click()`);
    assert.equal(await page.until(`!${rows}[0].classList.contains("hidden-node")`), true);

    // The layer's row folds its items away.
    await page.evaluate(`${rows}[0].click()`);
    assert.equal(await page.until(`${rows}.length === 1`), true);
    await page.evaluate(`${rows}[0].click()`);
    assert.equal(await page.until(`${rows}.length === 4`), true);

    // Groups head their items, after those of none; the search keeps what has its text, and
    // Return focuses each in turn. A focused item's facts are rows of its card, with Copy.
    await page.evaluate(`geometryView.setAnnotations(${JSON.stringify(JSON.stringify({
      schema: "geometryview.annotations/1", id: "card", title: "Card",
      items: [
        { id: "two", title: "Two parts", group: "Pairs", emphasis: [
          { target: { occurrence: pathOf(parts[0]) }, tone: "caution" },
          { target: { occurrence: pathOf(parts[1]) }, tone: "caution" }] },
        { id: "one", title: "One part", label: "Lonely", tone: "critical",
          facts: [{ key: "Mass", value: "12 g" }, { key: "Count", value: 3 }],
          emphasis: [{ target: { occurrence: pathOf(parts[2]) }, tone: "critical" }] },
        { id: "gone", title: "Gone", group: "Pairs", emphasis: [{ target: { names: ["nothing here"] }, tone: "note" }] },
      ],
    }))})`);
    assert.equal(await page.until(`${rows}.length === 5`), true);
    assert.deepEqual(await page.evaluate(`${rows}.map((r) => (r.classList.contains("heading") ? "# " : "") + r.querySelector(".name").textContent)`),
                     ["Card", "One part", "# Pairs", "Two parts", "Gone"]);
    const search = `document.querySelector(".structure .notes-search input")`;
    await page.evaluate(`(() => { const s = ${search}; s.value = "lonely"; s.dispatchEvent(new Event("input")); })()`);
    assert.equal(await page.until(`${rows}.length === 2`), true);
    assert.equal(await page.evaluate(`document.querySelector(".structure .notes-search .match").textContent`), "1 found");
    await page.evaluate(`${search}.dispatchEvent(new KeyboardEvent("keydown", { key: "Enter" }))`);
    assert.equal(await page.until(`document.querySelector(".tree.notes .row.selected")?.querySelector(".name").textContent === "One part"`), true);
    assert.equal(await page.until(`[...document.querySelectorAll(".detail-content .g-text")].some((t) => t.textContent === "12 g")`), true);
    assert.equal(await page.evaluate(`document.querySelector(".detail-content [data-target]") !== null`), true);
    assert.equal(await page.evaluate(`geometryView.detailFacts()`), "Mass\t12 g\nCount\t3\n");
    await page.evaluate(`(() => { const s = ${search}; s.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape" })); })()`);
    assert.equal(await page.until(`${rows}.length === 5`), true);
    await page.key("Escape", "Escape");

    // The footer's context is remembered; Parts shows the tree again.
    await page.evaluate(`[...document.querySelectorAll(".structure .footer.context button")][1].click()`);
    assert.equal(await page.evaluate(`localStorage.getItem("annotations.context")`), "glass");
    await page.evaluate(`[...document.querySelectorAll(".structure .footer.context button")][0].click()`);
    await page.evaluate(`document.querySelector(".structure .modes button").click()`);
    assert.equal(await page.evaluate(`document.querySelector(".tree.notes").hidden`), true);
    // With no layer left, the switch between them goes.
    await page.evaluate("geometryView.clearAnnotations()");
    assert.equal(await page.until(`document.querySelector(".structure .modes").hidden`), true);
  } finally {
    page.close();
  }
});

// The GeometryView protocol against the real page: a program opens, finds, marks, focuses, moves
// the camera, cuts, picks and pictures, and hears what the person does. Its timings are written
// up in Docs/measurements/extensions/e5.md.
test("a program drives the page over the protocol, and hears what the person does", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "e2e" } });
  const page = await devtools();
  const heard = { camera: [], focus: [], selection: [], pick: [], style: [], hover: [], model: [] };
  for (const event of Object.keys(heard)) client.on(event, (params) => heard[event].push({ params, at: performance.now() }));
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 5));
    }
    return check();
  };
  try {
    // Open, describe, find.
    const opened = await client.request("open", { path: model });
    assert.equal(opened.parts, 37);
    const described = await client.request("describe");
    assert.equal(described.files[0].name, basename(model));
    assert.match(described.files[0].hash, /^[0-9a-f]{32}$/);
    assert.equal(described.files[0].bytes, statSync(model).size);
    assert.equal(described.files[0].path, model); // the launcher opened it, so the page has its path
    assert.equal(described.files[0].document, 0);
    assert.equal(described.files[0].kind, "step");
    const found = await client.request("structure", { filter: "housing" });
    const housing = found.rows.find((row) => row.name === "housing");
    assert.ok(housing.path.length >= 2 && housing.path.every((id) => /^#\d+$/.test(id)), JSON.stringify(housing));
    assert.equal((await client.request("structure", { max: 3 })).rows.length, 3);

    await client.subscribe(Object.keys(heard));

    // A layer of the program's own, focused and left.
    const report = await client.request("layers.set", {
      schema: "geometryview.annotations/1", id: "e2e", title: "E2E",
      items: [{ id: "housing", title: "Housing", emphasis: [{ target: { occurrence: housing.path }, tone: "caution" }] }],
    });
    assert.equal(report.layer, "e2e");
    assert.equal(report.targets.ok, 1);
    assert.deepEqual(await client.request("focus", { layer: "e2e", item: "housing" }), { layer: "e2e", item: "housing" });
    assert.ok(await waitFor(() => heard.focus.some((f) => f.params.layer === "e2e")));
    await client.request("focus", {});
    assert.ok(await waitFor(() => heard.focus.at(-1)?.params.layer === undefined));
    assert.deepEqual((await client.request("layers.list")).layers.map((l) => [l.id, l.shown]), [["e2e", true]]);

    // The state it starts in (2.4): describe says the look, the projection and the focus, as the
    // style and focus events and camera.get say them. A style chosen as an AI app's tool chooses one.
    const styleBefore = described.style;
    assert.equal(typeof styleBefore?.style, "string");
    const chosen = STYLES.find((name) => name !== styleBefore.style && name !== "studio");
    await viewer.bridge.request("show", { style: STYLES.indexOf(chosen) });
    assert.ok(await waitFor(() => heard.style.at(-1)?.params.style === chosen), JSON.stringify(heard.style));
    await client.request("focus", { layer: "e2e", item: "housing" });
    assert.ok(await waitFor(() => heard.focus.at(-1)?.params.layer === "e2e"));
    const startsIn = await client.request("describe");
    assert.deepEqual(startsIn.style, heard.style.at(-1).params);
    assert.deepEqual(startsIn.focus, heard.focus.at(-1).params);
    assert.equal(startsIn.projection, (await client.request("camera.get")).projection);
    await client.request("focus", {});
    assert.ok(await waitFor(() => heard.focus.at(-1)?.params.layer === undefined));
    assert.deepEqual((await client.request("describe")).focus, {});
    await viewer.bridge.request("show", { style: STYLES.indexOf(styleBefore.style) });
    assert.ok(await waitFor(() => heard.style.at(-1)?.params.style === styleBefore.style));

    // Its row in the list under the pointer: heard as the item hovered, and nothing once left.
    const itemRow = `[...document.querySelectorAll(".tree.notes .row")].find((r) => r.querySelector(".name")?.textContent === "Housing")`;
    assert.equal(await page.until(`Boolean(${itemRow})`), true);
    await page.evaluate(`${itemRow}.dispatchEvent(new PointerEvent("pointerenter"))`);
    assert.ok(await waitFor(() => heard.hover.some((h) => h.params.layer === "e2e" && h.params.item === "housing")));
    await page.evaluate(`document.querySelector(".tree.notes").dispatchEvent(new PointerEvent("pointerleave"))`);
    assert.ok(await waitFor(() => heard.hover.length > 0 && Object.keys(heard.hover.at(-1).params).length === 0));

    // Places the item gives: one at once, stepped through, and one it hasn't refused. Items stepped
    // through the program's own layer; the context set.
    const { min, max } = described;
    const middle = min.map((v, k) => (v + max[k]) / 2);
    await client.request("layers.patch", { id: "e2e", items: { set: [
      { id: "housing", title: "Housing", emphasis: [{ target: { occurrence: housing.path }, tone: "caution" }],
        places: [{ title: "Low corner", frame: { min, max: middle } }, { frame: { min: middle, max } }] },
      { id: "again", title: "Again", emphasis: [{ target: { occurrence: housing.path }, tone: "note" }] }] } });
    const atPlace = (place, title) => ({ layer: "e2e", item: "housing", place, places: 2, placement: place,
                                         placements: 2, ...(title ? { title } : {}) });
    assert.deepEqual(await client.request("focus", { layer: "e2e", item: "housing", place: 1 }), atPlace(1, "Low corner"));
    assert.deepEqual(await client.request("focus.step", { by: "place" }), atPlace(2));
    assert.deepEqual(await client.request("focus.step", { by: "place", direction: -1 }), atPlace(1, "Low corner"));
    await assert.rejects(client.request("focus", { layer: "e2e", item: "housing", place: 3 }),
                         (error) => error.code === -32602 && /no place 3/.test(error.message));
    assert.deepEqual(await client.request("focus.step", {}), { layer: "e2e", item: "again" });
    assert.deepEqual(await client.request("focus.step", {}), { layer: "e2e", item: "housing" });
    assert.deepEqual(await client.request("focus.context", { context: "glass" }), {});
    await client.request("focus.context", { context: "quiet" });
    await client.request("focus", {});
    await client.request("layers.patch", { id: "e2e", items: { remove: ["again"] } });

    // The camera: read, set, and heard once a frame draws it.
    const camera = await client.request("camera.get");
    assert.equal(camera.projection, "orthographic");
    assert.ok(camera.viewport.width > 0 && camera.clear.left >= 0);
    const target = camera.target;
    const eye = [target[0], target[1] - 500, target[2]];
    heard.camera.length = 0;
    const asked = performance.now();
    await client.request("camera.set", { eye, target, up: [0, 0, 1] });
    assert.ok(await waitFor(() => heard.camera.some((c) => Math.abs(c.params.eye[1] - eye[1]) < 1e-6)));
    const cameraMs = heard.camera.find((c) => Math.abs(c.params.eye[1] - eye[1]) < 1e-6).at - asked;
    const now = await client.request("camera.get");
    assert.deepEqual(now.eye.map((v) => Math.round(v * 1000)), eye.map((v) => Math.round(v * 1000)));
    await client.request("camera.frame", { box: { min: [-10, -10, -10], max: [10, 10, 10] }, from: [0, 0, 1] });
    const framed = await client.request("camera.get");
    assert.ok(framed.eye[2] > framed.target[2]);
    await client.request("camera.set", { projection: "perspective" });
    assert.equal((await client.request("camera.get")).projection, "perspective");
    await client.request("camera.set", { projection: "orthographic" });

    // Everything in view again, then what lies in the middle of the clear area.
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 800));
    const view = await client.request("camera.get");
    const x = view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2;
    const y = view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2;
    const hit = await client.request("pick", { x, y });
    assert.ok(Number.isInteger(hit.part) && hit.path?.length > 0, JSON.stringify(hit));
    assert.equal(hit.point.length, 3);
    assert.deepEqual(await client.request("pick", { x: -10, y }), {});

    // A click by the person: what they clicked, then the selection it made, with addresses.
    heard.pick.length = 0;
    heard.selection.length = 0;
    await page.click(x, y);
    assert.ok(await waitFor(() => heard.pick.length > 0 && heard.selection.length > 0));
    assert.equal(heard.pick[0].params.part, hit.part);
    assert.ok(heard.pick[0].at <= heard.selection[0].at);
    assert.ok(heard.selection.at(-1).params.selected[0].path.length > 0);

    // A cut, and none.
    await client.request("section", { planes: [{ point: view.target, normal: [0, 0, 1] }] });
    await client.request("section", { planes: [] });
    await assert.rejects(client.request("section", { planes: [{ point: [0], normal: [0, 0, 1] }] }),
                         (error) => error.code === -32602);

    // What the person sees, as a PNG.
    const picture = await client.request("picture");
    assert.equal(Buffer.from(picture.png, "base64").subarray(1, 4).toString("latin1"), "PNG");
    assert.ok(picture.width > 0 && picture.height > 0);

    // A layer of 1 MB: from the request to its report, once it is resolved.
    const items = [];
    for (let i = 0; JSON.stringify(items).length < 1_000_000; ++i) {
      items.push({ id: `i${i}`, title: `Item ${i}`, body: "b".repeat(200),
                   emphasis: [{ target: { occurrence: housing.path }, tone: "note" }] });
    }
    const big = { schema: "geometryview.annotations/1", id: "big", title: "Big", items };
    const sentBig = performance.now();
    const bigReport = await client.request("layers.set", big);
    const bigMs = performance.now() - sentBig;
    assert.equal(bigReport.items, items.length);
    await client.request("layers.clear", { id: "big" });

    // Nothing is sent while nothing changes.
    await new Promise((done) => setTimeout(done, 1000));
    const quiet = Object.values(heard).reduce((n, list) => n + list.length, 0);
    await new Promise((done) => setTimeout(done, 2000));
    assert.equal(Object.values(heard).reduce((n, list) => n + list.length, 0), quiet, "silent while still");

    process.stdout.write(`# protocol: camera event ${cameraMs.toFixed(1)} ms after camera.set; ` +
                         `${(JSON.stringify(big).length / 1e6).toFixed(2)} MB layer (${items.length} items) ` +
                         `reported in ${bigMs.toFixed(0)} ms\n`);
    await client.request("layers.clear", {});
  } finally {
    page.close();
    client.close();
  }
});

// Items whose pins crowd show as a count, "×3", never read as an item's label "3"; the pointer on
// it lists their labels beside it, and a line lights its item and focuses it when chosen
// (annotations-1.md, "Pins that crowd become a count").
test("a count lists its items while the pointer is on it, and a line focuses its item", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "e2e" } });
  const page = await devtools();
  const heard = { hover: [], focus: [] };
  for (const event of Object.keys(heard)) client.on(event, (params) => heard[event].push(params));
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 20));
    }
    return check();
  };
  try {
    await client.request("subscribe", { events: ["hover", "focus"] });
    const { min, max } = await client.request("open", { path: model });
    const middle = min.map((v, k) => (v + max[k]) / 2);
    // Three items pinned on one spot: no nearer view parts them.
    const item = (id, label, tone) => ({ id, title: label, label, tone, shapes: [{ kind: "point", at: middle }] });
    await client.request("layers.set", { schema: "geometryview.annotations/1", id: "crowd", title: "Crowd",
                                         items: [item("a", "Alpha", "note"), item("b", "Bravo", "critical"),
                                                 item("c", "Charlie", "caution")] });
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 800));
    const view = await client.request("camera.get");
    const x = view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2;
    const y = view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2;
    // On the count, then right of it, along its list: three lines a little under 15 points apart,
    // centred on it, strongest tone first. The middle one is Charlie's, caution.
    await page.move(x, y);
    await new Promise((done) => setTimeout(done, 300));
    heard.hover.length = 0;
    for (let along = 2; along <= 24; along += 2) await page.move(x + along, y); // never off the list
    assert.ok(await waitFor(() => heard.hover.some((h) => h.layer === "crowd")), JSON.stringify(heard.hover));
    assert.deepEqual(heard.hover.filter((h) => h.layer).at(-1), { layer: "crowd", item: "c" });
    if (process.env.GEOMETRYVIEW_SHOTS) writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "count-list.png"), await page.screenshot());
    // Chosen: its item is focused.
    await page.click(x + 24, y);
    assert.ok(await waitFor(() => heard.focus.some((f) => f.item === "c")), JSON.stringify(heard.focus));
    await client.request("focus", {});
    await client.request("layers.clear", {});
  } finally {
    page.close();
    client.close();
  }
});

// describe's files give their size and hash on the page as everywhere (protocol-1.md): a file
// imported for the first time, whose cache header the page's engine never read, as well as one
// opened again from the cache it kept.
test("describe gives a file's size and hash, imported first or opened again", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "e2e" } });
  const folder = mkdtempSync(join(tmpdir(), "gv-describe-"));
  try {
    // A file this browser never imported: a name and time of its own.
    const fresh = join(folder, `groove-${Date.now()}.step`);
    copyFileSync(fileURLToPath(new URL("../../Tests/data/groove_block.step", import.meta.url)), fresh);
    const size = statSync(fresh).size;
    await client.request("open", { path: fresh });
    const first = (await client.request("describe")).files[0];
    assert.equal(first.name, basename(fresh));
    assert.equal(first.bytes, size);
    assert.match(first.hash ?? "", /^[0-9a-f]{32}$/);
    // Opened again: from the cache it kept, whose header the engine reads.
    await client.request("open", { path: fresh });
    const again = (await client.request("describe")).files[0];
    assert.equal(again.bytes, size);
    assert.equal(again.hash, first.hash);
  } finally {
    client.close();
    rmSync(folder, { recursive: true, force: true });
  }
});

test("protocol 2: a program draws on the model and the view, and hears of its items alone", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "drawer" },
                                 protocols: [2, 1] });
  const other = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "other" } });
  const page = await devtools();
  const heard = { mine: [], theirs: [] };
  client.on("hover", (params) => heard.mine.push(params));
  other.on("hover", (params) => heard.theirs.push(params));
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 5));
    }
    return check();
  };
  try {
    assert.equal(client.welcome.protocol, "2.4");
    const { min, max } = await client.request("open", { path: model });
    const middle = min.map((v, k) => (v + max[k]) / 2);
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 800));
    const view = await client.request("camera.get");
    // Below the middle of the clear area, where the label below isn't.
    const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
    const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) * 0.8);

    // A thick line on the view across there, a line across the model, and a label the service
    // places at the model's middle.
    const report = await client.request("draw.set", { id: "probe", items: [
      { kind: "line", anchor: "view", points: [[x - 80, y], [x + 80, y]], colour: "#ff0000", width: 8 },
      { kind: "line", points: [min, max], colour: "#00a000", pattern: "dashed", hidden: "over" },
      { kind: "text", at: middle, text: "Middle", layout: "service", tone: "accent" },
      { kind: "wave" }] });
    assert.deepEqual({ ...report, skipped: report.skipped?.length },
                     { drawing: "probe", items: 4, drawn: 3, skipped: 1 });

    // Picked and hovered: its own item, to it; nothing, to the other session.
    assert.deepEqual(await client.request("pick", { x, y }), { drawing: "probe", item: 0 });
    assert.deepEqual(await other.request("pick", { x, y }), {});
    await client.subscribe(["hover"]);
    await other.subscribe(["hover"]);
    await page.move(x - 200, y - 150);
    await page.move(x + 40, y);
    assert.ok(await waitFor(() => heard.mine.some((h) => h.drawing === "probe" && h.item === 0)),
              JSON.stringify(heard.mine));
    assert.ok(await waitFor(() => heard.theirs.some((h) => Object.keys(h).length === 0)));
    assert.ok(!heard.theirs.some((h) => h.drawing !== undefined));

    // What the person sees shows it.
    const picture = await client.request("picture");
    assert.equal(Buffer.from(picture.png, "base64").subarray(1, 4).toString("latin1"), "PNG");

    // Cleared, it is gone. Where the model is, in the middle: a line drawn over it by the session
    // is no part to the other, until the session goes, taking its drawings with it.
    await client.request("draw.clear", { id: "probe" });
    assert.equal((await client.request("pick", { x, y })).drawing, undefined);
    const yMiddle = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
    const part = await other.request("pick", { x, y: yMiddle });
    assert.ok(Number.isInteger(part.part), JSON.stringify(part));

    // Its appearance over that part: coloured and lit, the picture changes; hidden, the part is no
    // longer what lies there; cleared, it is back as it was.
    const pickedThere = async (check) => {
      for (const end = Date.now() + 5000; Date.now() < end;) {
        if (check(await other.request("pick", { x, y: yMiddle }))) return true;
        await new Promise((done) => setTimeout(done, 50));
      }
      return false;
    };
    const plain = (await other.request("picture")).png;
    assert.deepEqual(await client.request("appearance.set", { id: "look", items: [
      { target: { occurrence: part.path }, colour: "#ff0000", lit: true }] }), { appearance: "look", items: 1, applied: 1 });
    assert.notEqual((await other.request("picture")).png, plain, "the part is drawn red");
    await client.request("appearance.set", { id: "look", items: [{ target: { occurrence: part.path }, hidden: true }] });
    assert.ok(await pickedThere((picked) => picked.part !== part.part), "hidden, the part isn't picked");
    await client.request("appearance.clear", { id: "look" });
    assert.ok(await pickedThere((picked) => picked.part === part.part), "cleared, it is back");
    assert.equal((await other.request("picture")).png, plain);

    // A mesh drawn around the whole model, once packed, is what lies in the middle: its own, to
    // the session; nothing, to the other. See-through, it is clicked through, as a fainter part
    // is. Cleared, the part is there again.
    const box = boxMesh(min, max);
    assert.deepEqual(await client.request("draw.set", { id: "box", items: [
      { kind: "mesh", ...box, tone: "accent" }] }), { drawing: "box", items: 1, drawn: 1 });
    let boxed = {};
    for (const end = Date.now() + 10000; Date.now() < end && boxed.drawing === undefined;) {
      await new Promise((done) => setTimeout(done, 50));
      boxed = await client.request("pick", { x, y: yMiddle });
    }
    assert.deepEqual(boxed, { drawing: "box", item: 0 });
    assert.deepEqual(await other.request("pick", { x, y: yMiddle }), {});
    const toned = (await other.request("picture")).png;
    assert.notEqual(toned, plain, "the mesh is drawn");
    // Coloured by a field over its corners: the same mesh, so nothing is packed again.
    const values = [0, 1, 2, 3, 4, 5, 6, 7];
    await client.request("draw.set", { id: "box", items: [
      { kind: "mesh", ...box, field: { values, map: "inferno" } }] });
    let fielded = toned;
    for (const end = Date.now() + 5000; Date.now() < end && fielded === toned;) {
      await new Promise((done) => setTimeout(done, 50));
      fielded = (await other.request("picture")).png;
    }
    assert.notEqual(fielded, toned, "the field colours the mesh");
    await client.request("draw.set", { id: "box", items: [{ kind: "mesh", ...box, tone: "accent", opacity: 0.5 }] });
    assert.ok(await pickedThere((picked) => picked.part === part.part), "see-through, it is clicked through");
    await client.request("draw.clear", { id: "box" });
    assert.ok(await pickedThere((picked) => picked.part === part.part), "cleared, the part is there");
    // Drawn again as it was: the page kept what it packed, and doesn't pack it again.
    const packs = await page.evaluate("geometryViewMeshPacks()");
    assert.ok(packs.packed >= 1 && packs.kept >= 1, JSON.stringify(packs));
    await client.request("draw.set", { id: "box", items: [{ kind: "mesh", ...box, tone: "accent" }] });
    let again = {};
    for (const end = Date.now() + 10000; Date.now() < end && again.drawing === undefined;) {
      await new Promise((done) => setTimeout(done, 50));
      again = await client.request("pick", { x, y: yMiddle });
    }
    assert.deepEqual(again, { drawing: "box", item: 0 });
    assert.equal((await page.evaluate("geometryViewMeshPacks()")).packed, packs.packed, "packed once, kept since");
    await client.request("draw.clear", { id: "box" });
    assert.ok(await pickedThere((picked) => picked.part === part.part), "cleared again, the part is there");

    await client.request("draw.set", { id: "again", items: [
      { kind: "line", anchor: "view", points: [[x - 80, yMiddle], [x + 80, yMiddle]], colour: "#ff0000", width: 8 }] });
    assert.deepEqual(await other.request("pick", { x, y: yMiddle }), {});
    client.close();
    let after = {};
    for (const end = Date.now() + 5000; Date.now() < end && after.part === undefined;) {
      await new Promise((done) => setTimeout(done, 50));
      after = await other.request("pick", { x, y: yMiddle });
    }
    assert.deepEqual(after, part);
  } finally {
    page.close();
    client.close();
    other.close();
  }
});

test("protocol 2.2: a program focuses its own item, shows a close view, frames turning and goes back", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "focuser" },
                                 protocols: [2, 1] });
  const keep = process.env.GEOMETRYVIEW_E2E_PICTURE;
  const picture = async (name) => {
    const png = (await client.request("picture")).png;
    if (keep) writeFileSync(keep.replace(/\.png$/, `-${name}.png`), Buffer.from(png, "base64"));
    return png;
  };
  const changed = async (before, name) => {
    let now = before;
    for (const end = Date.now() + 5000; Date.now() < end && now === before;) {
      await new Promise((done) => setTimeout(done, 50));
      now = await picture(name);
    }
    return now;
  };
  try {
    const { min, max } = await client.request("open", { path: model });
    const middle = min.map((v, k) => (v + max[k]) / 2);
    const across = Math.max(...max.map((v, k) => v - min[k]));
    await new Promise((done) => setTimeout(done, 800));
    const start = await client.request("camera.get");

    // Two thick lines across the model; then the second focused, the first stepping back.
    await client.request("draw.set", { id: "marks", items: [
      { kind: "line", points: [min, max], colour: "#d02020", width: 6 },
      { kind: "line", points: [[min[0], max[1], middle[2]], [max[0], min[1], middle[2]]], colour: "#2040d0", width: 6 }] });
    const drawn = await changed("", "drawn");
    await client.request("draw.focus", { drawing: "marks", item: 1, meshes: "quiet" });
    const focused = await changed(drawn, "focused");
    assert.notEqual(focused, drawn, "the first line steps back");

    // A close view of the middle, beside the main one.
    await client.request("views.set", { id: "near", at: middle, size: across / 8, letter: "B" });
    const viewed = await changed(focused, "viewed");
    assert.notEqual(viewed, focused, "the close view shows");

    // Framed turning about a small box at the middle, and back to where the view was.
    const small = { min: middle.map((v) => v - across / 20), max: middle.map((v) => v + across / 20) };
    await client.request("camera.frame", { box: small, turn: true });
    const framed = await client.request("camera.get");
    assert.ok(framed.height < start.height * 0.5, JSON.stringify([framed.height, start.height]));
    await client.request("camera.back", { fly: false });
    const back = await client.request("camera.get");
    for (const k of [0, 1, 2]) {
      assert.ok(Math.abs(back.eye[k] - start.eye[k]) < 1e-6 * across, JSON.stringify([back.eye, start.eye]));
    }

    // Left and cleared, the view is as it was before.
    await client.request("views.clear", {});
    await client.request("draw.focus", {});
    const left = await changed(viewed, "left");
    assert.equal(left, drawn);
    await client.request("draw.clear", {});
  } finally {
    client.close();
  }
});

// Docs/api/protocol-2.md's examples, read from the file and run against the page as written, so the
// reference can't drift from what the viewer does. Each ```json block is one or more values: a
// program's request, answered as `→` shows; the viewer's ask, answered as `←` shows; an event; or a
// method's params or result, told by its keys. `…` and `[...]` stand for what the text leaves out:
// a mesh's left out is a box's.
function protocolExamples(text) {
  const values = [];
  for (const [, block] of text.matchAll(/```json\n([\s\S]*?)```/g)) {
    const source = block.replace(/,\s*…/g, "").replace(/\[\.\.\.\]/g, "[]");
    for (let at = 0; at < source.length;) {
      const start = source.indexOf("{", at);
      if (start < 0) break;
      const arrow = source.slice(at, start).trim();
      let depth = 0, inString = false, end = start;
      for (; end < source.length; ++end) {
        const c = source[end];
        if (inString) {
          if (c === "\\") ++end;
          else if (c === '"') inString = false;
        } else if (c === '"') inString = true;
        else if (c === "{") ++depth;
        else if (c === "}" && --depth === 0) break;
      }
      values.push({ value: JSON.parse(source.slice(start, end + 1)),
                    answers: arrow === "→" || arrow === "←" });
      at = end + 1;
    }
  }
  // Each value with the answer the block gives it, if any.
  const examples = [];
  for (const { value, answers } of values) {
    if (answers && examples.length > 0) examples.at(-1).answer = value;
    else examples.push({ value });
  }
  return examples;
}

test("protocol-2.md's examples run against the page as written", { skip: !enabled }, async () => {
  const examples = protocolExamples(readFileSync(new URL("../../Docs/api/protocol-2.md", import.meta.url), "utf8"));
  assert.ok(examples.length >= 20, String(examples.length));
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "reader" },
                                 protocols: [2, 1] });
  const welcome = client.welcome;
  // A target the model doesn't have is refused as such, not for its shape.
  const unresolved = (error) => error.code === -32602 && /names nothing|ambiguous|stale|unsupported/.test(error.message);
  // A mesh whose points the text leaves out: a box's.
  const filled = (items) => items.map((item) => {
    if (item.kind !== "mesh") return item;
    const box = boxMesh([0, 0, 0], [40, 20, 10], 0);
    const mesh = { ...item };
    if (Array.isArray(mesh.positions) && mesh.positions.length === 0) Object.assign(mesh, box);
    if (mesh.field && mesh.field.values.length === 0) {
      mesh.field = { ...mesh.field, values: Array.from({ length: 8 }, (_, k) => k * 50) };
    }
    return mesh;
  });
  const ran = new Map();
  const count = (kind) => ran.set(kind, (ran.get(kind) ?? 0) + 1);
  try {
    await client.request("open", { path: model });
    // The drawing draw.focus's example names, with its item 3.
    await client.request("draw.set", { id: "findings", items: Array.from({ length: 4 }, (_, k) => (
      { kind: "point", at: [k * 10, 0, 0] })) });
    for (const { value, answer } of examples) {
      const label = JSON.stringify(value).slice(0, 120);
      if (value.jsonrpc && value.method && typeof value.id === "number") {
        // A program's request; hello is the handshake connect made, in that shape.
        if (value.method === "hello") {
          assert.deepEqual(Object.keys(value.params).sort(), ["client", "protocols", "token"], label);
          count("hello");
          continue;
        }
        const result = await client.request(value.method, value.params);
        if (answer) assert.deepEqual(result, answer, label);
        count("request");
      } else if (value.jsonrpc && value.method && typeof value.id === "string") {
        // The viewer's ask, and an answer of the shape it takes.
        const point = value.method.replace(/^hook\./, "");
        assert.ok(welcome.hooks.points.includes(point), label);
        assert.ok(answer && ("show" in answer.result || "select" in answer.result || "rows" in answer.result), label);
        count("hook");
      } else if (value.jsonrpc && value.method) {
        // An event, offered to a session of protocol 2, with the params the types give it.
        assert.ok(welcome.events.includes(value.method), label);
        count("event");
      } else if (value.method === "hooks.set") {
        assert.deepEqual(await client.request("hooks.set", value.params), { points: { hover: "owner" } }, label);
        await client.request("hooks.set", { points: [] });
        count("request");
      } else if (Array.isArray(value.items) && value.items.some((item) => item.kind)) {
        const report = await client.request("draw.set", { ...value, items: filled(value.items) });
        assert.equal(report.skipped, undefined, `${label}: ${JSON.stringify(report)}`);
        assert.equal(report.drawn, value.items.length, `${label}: ${JSON.stringify(report)}`);
        count("drawing");
      } else if (Array.isArray(value.items) && value.items.some((item) => item.target || item.targets)) {
        const report = await client.request("appearance.set", value);
        assert.equal(report.appearance, value.id);
        assert.equal(report.skipped, undefined, `${label}: ${JSON.stringify(report)}`);
        assert.equal(report.items, value.items.length);
        count("appearance");
      } else if (value.kind) {
        const report = await client.request("draw.set", { id: `example-${value.kind}`, items: filled([value]) });
        assert.equal(report.skipped, undefined, `${label}: ${JSON.stringify(report)}`);
        assert.equal(report.drawn, 1, `${label}: ${JSON.stringify(report)}`);
        count("item");
      } else if (value.html !== undefined) {
        assert.deepEqual(await client.request("html.show", value), answer, label);
        await client.request("html.hide", { id: value.id });
        count("panel");
      } else if (value.a && value.b) {
        // Its targets aren't this model's: refused for that, not for its shape.
        await assert.rejects(client.request("scene.distance", value), unresolved, label);
        assert.deepEqual(Object.keys(answer).sort(), ["distance", "from", "to"]);
        count("query");
      } else if (value.drawing !== undefined || value.appearance !== undefined) {
        // A report, as the viewer gives one: its keys among those the text names.
        const given = value.drawing !== undefined
          ? await client.request("draw.set", { id: value.drawing, items: [{ kind: "point", at: [0, 0, 0] }] })
          : await client.request("appearance.set", { id: value.appearance, items: [{ target: { part: "#999999" }, hidden: true }] });
        for (const key of Object.keys(given)) assert.ok(key in value, `${label}: ${key}`);
        count("report");
      } else if (value.faces && value.node !== undefined) {
        // scene.faces's answer, for the body in the middle of the view.
        const view = await client.request("camera.get");
        const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
        const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
        const { node } = await client.request("pick", { x, y });
        assert.ok(Number.isInteger(node), label);
        const faces = await client.request("scene.faces", { node });
        assert.deepEqual(Object.keys(faces).sort(), Object.keys(value).sort(), label);
        for (const key of Object.keys(faces.faces[0])) assert.ok(key in value.faces[0], `${label}: ${key}`);
        count("result");
      } else {
        assert.fail(`an example no rule runs: ${label}`);
      }
    }
    assert.deepEqual(Object.fromEntries([...ran].sort()),
                     { appearance: 1, drawing: 3, event: 2, hello: 1, hook: 1, item: 4, panel: 1, query: 1,
                       report: 2, request: 7, result: 1 });
  } finally {
    await client.request("draw.clear", {}).catch(() => {});
    await client.request("appearance.clear", {}).catch(() => {});
    await client.request("views.clear", {}).catch(() => {});
    client.close();
  }
});

// The geometry linter's four paused asks (ADR 0023), built as a program on api/2 alone
// (linter-asks.mjs): place shapes, a light hover over its own, a phantom and stand-offs.
test("protocol 2.2: the linter's four paused asks, built as a program", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "linter" },
                                 protocols: [2, 1] });
  const page = await devtools();
  const keep = process.env.GEOMETRYVIEW_E2E_PICTURE;
  const picture = async (name) => {
    const png = (await client.request("picture")).png;
    if (keep) writeFileSync(keep.replace(/\.png$/, `-lint-${name}.png`), Buffer.from(png, "base64"));
    return png;
  };
  const changed = async (before, name) => {
    let now = before;
    for (const end = Date.now() + 5000; Date.now() < end && now === before;) {
      await new Promise((done) => setTimeout(done, 50));
      now = await picture(name);
    }
    return now;
  };
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 10));
    }
    return check();
  };
  try {
    await client.request("open", { path: model });
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 800));
    const view = await client.request("camera.get");
    const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
    const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
    const picked = await client.request("pick", { x, y });
    assert.ok(Number.isInteger(picked.node), JSON.stringify(picked));
    const [box] = (await client.request("scene.box", { nodes: [picked.node] })).boxes;
    await page.move(10, 10);
    const plain = await picture("plain");

    const lint = await lintAsks(client, picked, box);
    assert.equal(lint.reports.layer.targets.ok, 1, JSON.stringify(lint.reports.layer));
    assert.deepEqual(lint.reports.hooks, { points: { hover: "owner" } });
    assert.equal(lint.reports.phantom.drawn, 1, JSON.stringify(lint.reports.phantom));
    assert.equal(lint.reports.dimensions.drawn, 2, JSON.stringify(lint.reports.dimensions));
    const drawn = await changed(plain, "drawn");
    assert.notEqual(drawn, plain, "the phantom and the stand-offs show");

    // Place shapes: drawn as the focus reaches each place, gone as it leaves.
    await client.request("focus", { layer: "lint", item: "wall", place: 1 });
    assert.ok(await waitFor(() => lint.drawn.at(-1) === 1), JSON.stringify(lint.drawn));
    assert.equal(lint.reports.place.drawn, 3, JSON.stringify(lint.reports.place));
    const first = await changed(drawn, "place-1");
    await client.request("focus.step", { by: "place" });
    assert.ok(await waitFor(() => lint.drawn.at(-1) === 2), JSON.stringify(lint.drawn));
    const second = await changed(first, "place-2");
    assert.notEqual(second, first, "the second place's shapes in the first's");
    await client.request("focus", {});
    assert.ok(await waitFor(() => lint.drawn.at(-1) === 0), JSON.stringify(lint.drawn));
    await client.request("camera.set", { eye: view.eye, target: view.target, up: view.up, height: view.height,
                                         fly: false });
    await new Promise((done) => setTimeout(done, 300));

    // A light hover: over its own finding's part, asked and lit in its colour.
    assert.equal((await client.request("pick", { x, y })).node, picked.node);
    await page.move(10, 10);
    const unlit = await picture("unlit");
    await page.move(x, y);
    assert.ok(await waitFor(() => lint.hovered.some((u) => u.node === picked.node)), JSON.stringify(lint.hovered));
    const lit = await changed(unlit, "lit");
    assert.notEqual(lit, unlit, "the part is lit in the linter's colour");
    await page.move(10, 10);
  } finally {
    await client.request("hooks.set", { points: [] }).catch(() => {});
    await client.request("layers.clear", { id: "lint" }).catch(() => {});
    await client.request("draw.clear", {}).catch(() => {});
    page.close();
    client.close();
  }
});

test("protocol 2.2: a program hears the pointer, a move once a frame, and the keys nothing takes", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "listener" },
                                 protocols: [2, 1] });
  const page = await devtools();
  const heard = { pointer: [], key: [] };
  client.on("pointer", (params) => heard.pointer.push(params));
  client.on("key", (params) => heard.key.push(params));
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 10));
    }
    return check();
  };
  try {
    await client.request("open", { path: model });
    await new Promise((done) => setTimeout(done, 800));
    const view = await client.request("camera.get");
    const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
    const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
    await client.subscribe(["pointer", "key"]);
    await page.move(x - 30, y);
    await page.move(x, y);
    assert.ok(await waitFor(() => heard.pointer.some((p) => p.kind === "move" && Math.abs(p.x - x) < 1)),
              JSON.stringify(heard.pointer));
    await page.click(x, y);
    assert.ok(await waitFor(() => heard.pointer.some((p) => p.kind === "up")), JSON.stringify(heard.pointer));
    const down = heard.pointer.find((p) => p.kind === "down");
    const up = heard.pointer.find((p) => p.kind === "up");
    assert.deepEqual([down.button, down.buttons, up.button, up.buttons], ["left", ["left"], "left", []]);
    assert.ok(Math.abs(down.x - x) < 1 && Math.abs(down.y - y) < 1, JSON.stringify(down));
    assert.ok(Number.isInteger(down.under.part) && Array.isArray(down.under.path), JSON.stringify(down));

    // A key nothing takes is said; one the viewer takes isn't.
    await page.key("j", "KeyJ");
    assert.ok(await waitFor(() => heard.key.length === 1));
    assert.deepEqual(heard.key[0], { key: "j", modifiers: [] });
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 300));
    assert.equal(heard.key.length, 1);

    // Unsubscribed, nothing more.
    await client.subscribe([]);
    const before = heard.pointer.length;
    await page.move(x + 30, y);
    await new Promise((done) => setTimeout(done, 300));
    assert.equal(heard.pointer.length, before);
  } finally {
    page.close();
    client.close();
  }
});

test("protocol 2: geometry queries measure the model as drawn, read on the page from its cache file", { skip: !enabled }, async () => {
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "measurer" }, protocols: [2, 1] });
  const old = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "old" } });
  const page = await devtools();
  try {
    const { min, max } = await client.request("open", { path: model });
    await assert.rejects(old.request("scene.box", { nodes: [0] }), (error) => error.code === -32601);

    // The open file's bytes, in pieces, as the launcher serves the page them: as on disk.
    const onDisk = readFileSync(model);
    for (const [offset, length] of [[0, 64], [1000, 300], [onDisk.length - 10, 100]]) {
      const read = await client.request("files.read", { document: 0, offset, length });
      assert.equal(read.size, onDisk.length);
      assert.deepEqual(Buffer.from(read.bytes, "base64"), onDisk.subarray(offset, offset + length), `${offset} ${length}`);
    }
    assert.equal((await client.request("files.read", { document: 0, offset: onDisk.length + 5, length: 10 })).bytes, "");
    await assert.rejects(client.request("files.read", { document: 3 }), /no file 3 open/);
    await assert.rejects(client.request("files.read", { length: 5 << 20 }), (error) => error.code === -32602);
    await assert.rejects(old.request("files.read", {}), (error) => error.code === -32601);

    // The whole model's box, from its points: within the box describe gives, and near it.
    const { boxes } = await client.request("scene.box", { nodes: [0] });
    assert.equal(boxes.length, 1);
    assert.equal(boxes[0].exact, true, JSON.stringify(boxes));
    for (let k = 0; k < 3; ++k) {
      assert.ok(boxes[0].min[k] >= min[k] - 1e-3 && boxes[0].max[k] <= max[k] + 1e-3, JSON.stringify({ boxes, min, max }));
      assert.ok(boxes[0].max[k] - boxes[0].min[k] > 0.9 * (max[k] - min[k]), JSON.stringify({ boxes, min, max }));
    }

    // The body in the middle of the view: its faces, named by the file's ids, and its mesh.
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 800));
    const view = await client.request("camera.get");
    const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
    const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
    const at = await client.request("scene.at", { x, y });
    assert.ok(Number.isInteger(at.node), JSON.stringify(at));
    assert.ok(Math.abs(Math.hypot(...at.normal) - 1) < 1e-6, JSON.stringify(at));
    const picked = await client.request("pick", { x, y });
    assert.deepEqual({ ...at, normal: undefined }, { ...picked, normal: undefined });

    const { faces } = await client.request("scene.faces", { node: at.node });
    assert.ok(faces.length > 0);
    assert.ok(faces.every((face) => /^#\d+$/.test(face.face) && face.area > 0), JSON.stringify(faces.slice(0, 3)));
    assert.ok(faces.some((face) => face.normal), "some face of a machined part is flat");
    const kinds = ["plane", "cylinder", "cone", "sphere", "torus", "revolution", "extrusion", "bspline", "offset", "other"];
    assert.ok(faces.every((face) => kinds.includes(face.kind)), JSON.stringify(faces.map((face) => face.kind)));
    assert.ok(faces.filter((face) => face.kind === "plane").every((face) => face.normal), "a plane is flat");

    const mesh = await client.request("scene.mesh", { node: at.node, encoding: "base64" });
    const triangles = Buffer.from(mesh.triangles, "base64").length / 12;
    assert.equal(Buffer.from(mesh.faces, "base64").length / 4, triangles);
    assert.equal(Buffer.from(mesh.positions, "base64").length % 12, 0);
    assert.ok(triangles > 0);
    const plain = await client.request("scene.mesh", { node: at.node });
    assert.equal(plain.triangles.length, triangles * 3);
    assert.equal(plain.faceIds.length, faces.length);

    // The body and the whole model touch; the body and itself, moved nowhere, too.
    const { rows } = await client.request("structure", {});
    const part = rows.find((row) => row.node === at.part);
    assert.ok(part, "the picked part is in the structure");
    const distance = await client.request("scene.distance", { a: { occurrence: part.path }, b: { names: [] } });
    assert.equal(distance.distance, 0);

    // Two parts apart: the distance is the gap between their nearest points.
    const others = rows.filter((row) => row.kind === "part" && row.node !== at.part).slice(0, 6);
    let apart = null;
    for (const other of others) {
      const found = await client.request("scene.distance", { a: { occurrence: part.path }, b: { occurrence: other.path } });
      if (found.distance > 0) {
        apart = found;
        break;
      }
    }
    assert.ok(apart, "some part stands apart from the picked one");
    assert.ok(Math.abs(Math.hypot(...apart.from.map((v, k) => v - apart.to[k])) - apart.distance) < 1e-6 * Math.max(1, apart.distance));

    // Errors, as the protocol numbers them.
    await assert.rejects(client.request("scene.faces", { node: 0 }), (error) => error.code === -32602);
    await assert.rejects(client.request("scene.distance", { a: { names: ["nothing here"] }, b: { names: [] } }),
                         (error) => error.code === -32602);
  } finally {
    page.close();
    client.close();
    old.close();
  }
});

test("protocol 2: a program answers what hover lights and what a click selects", { skip: !enabled }, async () => {
  const hooker = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "hooker" }, protocols: [2] });
  const page = await devtools();
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 5));
    }
    return check();
  };
  const asked = { hover: [], click: [] };
  const selections = [];
  let select = [];
  hooker.on("selection", (params) => selections.push(params.count));
  hooker.handle("hook.hover", ({ under }) => {
    asked.hover.push(under);
    return under.path ? { show: [{ target: { occurrence: under.path }, colour: "#ff0000", lit: true }] } : {};
  });
  hooker.handle("hook.click", ({ under, shift }) => {
    asked.click.push({ under, shift });
    return select === null ? { default: true } : { select };
  });
  try {
    await hooker.request("open", { path: model });
    await page.key("f", "KeyF");
    await new Promise((done) => setTimeout(done, 800));
    const view = await hooker.request("camera.get");
    const x = Math.round(view.clear.left + (view.viewport.width - view.clear.left - view.clear.right) / 2);
    const y = Math.round(view.clear.top + (view.viewport.height - view.clear.top - view.clear.bottom) / 2);
    const part = await hooker.request("pick", { x, y });
    assert.ok(Number.isInteger(part.part), JSON.stringify(part));
    await hooker.subscribe(["selection"]);
    assert.deepEqual(await hooker.request("hooks.set", { points: ["hover", "click"] }),
                     { points: { hover: "owner", click: "owner" } });
    // The Programs view says what it answers, and that it is asked first.
    assert.ok(await page.until(`document.querySelector(".structure .programs-view").textContent
                                  .includes("Answers hover and click, asked first")`), "the Programs view says so");

    // Over the part: it is asked, as a pick names it, and its answer lights the part in red.
    await page.move(10, 10);
    const plain = (await hooker.request("picture")).png;
    await page.move(x, y);
    assert.ok(await waitFor(() => asked.hover.some((under) => under.part === part.part)), JSON.stringify(asked.hover));
    const under = asked.hover.find((u) => u.part === part.part);
    assert.deepEqual(under.path, part.path);
    let lit = plain;
    for (const end = Date.now() + 5000; Date.now() < end && lit === plain;) {
      await new Promise((done) => setTimeout(done, 50));
      lit = (await hooker.request("picture")).png;
    }
    assert.notEqual(lit, plain, "the part is lit as the program said");

    // A click selects what the program says: nothing, then, answered `default`, the part.
    await page.click(x, y);
    assert.ok(await waitFor(() => asked.click.length === 1));
    assert.equal(asked.click[0].under.part, part.part);
    assert.equal(asked.click[0].shift, false);
    await new Promise((done) => setTimeout(done, 400));
    assert.ok(!selections.some((count) => count > 0), JSON.stringify(selections));
    select = null;
    await page.click(x, y);
    assert.ok(await waitFor(() => selections.at(-1) === 1), JSON.stringify(selections));

    // The card: asked about the selection, a part now; its rows show in the detail card, under its
    // name, and its toggle tells it.
    const used = [];
    hooker.on("command", (params) => used.push(params));
    hooker.handle("hook.card", ({ selection }) => (selection.count > 0
      ? { title: "Checked", rows: [{ kind: "value", key: "Wall", value: "2.5 mm" },
                                   { kind: "toggle", id: "thin", label: "Thin walls", on: false }] }
      : { default: true }));
    await hooker.request("hooks.set", { points: ["hover", "click", "card"] });
    assert.ok(await page.until(`(() => { const card = document.querySelector(".card.detail");
                                         return !card.hidden && card.textContent.includes("Wall") &&
                                                card.textContent.includes("HOOKER"); })()`));
    const toggle = await page.evaluate(`(() => {
      const r = document.querySelector('.card.detail [data-kind="7"]').getBoundingClientRect();
      return [Math.round(r.x + r.width / 2), Math.round(r.y + r.height / 2)]; })()`);
    await page.click(toggle[0], toggle[1]);
    assert.ok(await waitFor(() => used.some((u) => u.command === "thin" && u.panel === "card" && u.value === true)),
              JSON.stringify(used));

    // No longer answered, the viewer's own: nothing more is asked.
    await hooker.request("hooks.set", { points: [] });
    const count = asked.hover.length + asked.click.length;
    await page.move(10, 10);
    await page.move(x, y);
    await page.click(x, y);
    await new Promise((done) => setTimeout(done, 300));
    assert.equal(asked.hover.length + asked.click.length, count);
  } finally {
    page.close();
    hooker.close();
  }
});

test("a program's commands and panel show in the Structure card; the person's clicks and keys reach it alone", { skip: !enabled }, async () => {
  const checker = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "checker", version: "1.0" } });
  const page = await devtools();
  const heard = [];
  checker.on("command", (params) => heard.push(params));
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 5));
    }
    return check();
  };
  try {
    const commands = await checker.request("commands.set", { commands: [
      { id: "next", title: "Next finding", key: "n" },
      { id: "fit", title: "Fit the finding", key: "f" },
    ] });
    assert.deepEqual(commands.commands, [{ id: "next", key: "n" }, { id: "fit", refused: "GeometryView uses this key" }]);
    const sent = performance.now();
    const panel = await checker.request("panels.set", { id: "checks", title: "Checks", rows: [
      { kind: "heading", text: "Thin walls" },
      { kind: "value", key: "Findings", value: 3 },
      { kind: "toggle", id: "thin", label: "Show thin walls", on: false },
      { kind: "choice", id: "level", label: "Show", options: ["errors", "all"], value: "all" },
      { kind: "button", id: "export", label: "Export the report" },
    ] });
    assert.equal(panel.shown, true);
    assert.deepEqual(panel.problems, []);
    assert.ok(await page.until(`!document.querySelector(".structure .programs-view").hidden`), "the Programs view shows");
    const shownMs = performance.now() - sent;
    assert.equal(await page.evaluate(`document.querySelector(".structure .modes").textContent`), "PartsPrograms");

    // The controls, in order: the two commands, the toggle, the choice's two options, the button.
    const controls = await page.evaluate(`(() => {
      const seen = new Map();
      for (const node of document.querySelectorAll(".structure .panel-content > [data-target]")) {
        if (seen.has(node.dataset.target) || node.classList.contains("g-text")) continue;
        const r = node.getBoundingClientRect();
        seen.set(node.dataset.target, { x: r.x + r.width / 2, y: r.y + r.height / 2, width: r.width });
      }
      return [...seen.values()];
    })()`);
    assert.equal(controls.length, 6, JSON.stringify(controls));
    const toggle = controls[2];

    // A click on the toggle draws no frame of the model: only the card changes. The pointer comes
    // to rest on the card first, since leaving the model clears what it hovered, which is drawn.
    await page.move(toggle.x, toggle.y);
    await new Promise((done) => setTimeout(done, 800));
    await page.evaluate(`(() => {
      window.__submits = 0;
      const submit = GPUQueue.prototype.submit;
      GPUQueue.prototype.submit = function (...args) { window.__submits++; return submit.apply(this, args); };
    })()`);
    await new Promise((done) => setTimeout(done, 500));
    const still = await page.evaluate("window.__submits");
    await page.click(toggle.x, toggle.y);
    assert.ok(await waitFor(() => heard.length === 1));
    assert.deepEqual(heard[0], { command: "thin", panel: "checks", value: true });
    await new Promise((done) => setTimeout(done, 500));
    const submits = (await page.evaluate("window.__submits")) - still;
    assert.equal(still, 0, "nothing drawn while still");

    // The key it was given, and the shortcuts sheet that lists it under its name.
    await page.key("n", "KeyN");
    assert.ok(await waitFor(() => heard.length === 2));
    assert.deepEqual(heard[1], { command: "next" });
    const sheet = await page.evaluate(`document.querySelector(".sheet .grid").textContent`);
    assert.match(sheet, /This sheetcheckerNNext finding$/);

    // A command with a toolbar button: an icon of the viewer's, the title its tip, in a group of
    // its own before More; pressed, the program is told, as by its key.
    const again = await checker.request("commands.set", { commands: [
      { id: "next", title: "Next finding", key: "n", toolbar: "alert" },
      { id: "odd", title: "Its own icon", toolbar: "rocket" },
    ] });
    assert.deepEqual(again.commands, [{ id: "next", key: "n", toolbar: "alert" }, { id: "odd" }]);
    assert.deepEqual(again.problems, ["odd's toolbar icon is not one of the viewer's: it has no button"]);
    const pill = await page.until(`(() => {
      const b = [...document.querySelectorAll(".toolbar .program")].find((e) => !e.classList.contains("folded"));
      if (!b) return null;
      const r = b.getBoundingClientRect();
      return { x: r.x + r.width / 2, y: r.y + r.height / 2, tip: b.title || b.getAttribute("aria-label"),
               before: b.nextElementSibling?.dataset.tool };
    })()`);
    assert.ok(pill, "the button shows");
    assert.match(pill.tip, /Next finding/);
    assert.equal(pill.before, "more");
    await page.click(pill.x, pill.y);
    assert.ok(await waitFor(() => heard.length === 3));
    assert.deepEqual(heard[2], { command: "next" });

    // Gone with its program: the card is the parts' again, and the sheet lists none.
    checker.close();
    assert.ok(await page.until(`document.querySelector(".structure .programs-view").hidden`), "the Programs view goes");
    assert.equal(await page.evaluate(`document.querySelectorAll(".sheet .grid .program").length`), 0);
    assert.ok(await page.until(`document.querySelectorAll(".toolbar .program").length === 0`), "its button goes");
    process.stdout.write(`# programs: panel shown ${shownMs.toFixed(0)} ms after panels.set; ` +
                         `${submits} GPU submits after a toggle\n`);
    assert.equal(submits, 0, "a panel's change draws no frame");
  } finally {
    await page.evaluate("delete window.__submits").catch(() => {});
    page.close();
    checker.close();
  }
});

// An extension inside the viewer that says what its sandbox allows, in a panel of its own: its
// origin, the page's storage, the network (`listed`, which its manifest names, and `other`, which
// it doesn't), a file by path, WebAssembly, and a round trip to the viewer. Its toolbar button
// adds a row, so a press is seen to reach it.
const checksModule = (listed, other, home) => `
export async function activate(viewer) {
  const rows = [];
  const put = (key, value) => rows.push({ kind: "value", key, value: String(value) });
  put("protocol", viewer.welcome.protocol);
  put("inside", viewer.welcome.inside?.id);
  put("origin", self.origin);
  try { indexedDB.open("library"); put("idb", "opened"); } catch (e) { put("idb", e.name); }
  try { await navigator.storage.getDirectory(); put("opfs", "opened"); } catch (e) { put("opfs", e.name); }
  try { await fetch(${JSON.stringify(other)} + "/no"); put("other", "reached"); } catch (e) { put("other", "refused"); }
  try { put("listed", await (await fetch(${JSON.stringify(listed)} + "/yes")).text()); } catch (e) { put("listed", e.message); }
  try { await viewer.request("open", { path: "/etc/hosts" }); put("open", "opened"); } catch (e) { put("open", e.code); }
  try { await WebAssembly.instantiate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0])); put("wasm", "ran"); } catch (e) { put("wasm", e.name); }
  try { put("eval", new Function("return 'ran'")()); } catch (e) { put("eval", e.name); }
  put("nested", typeof Worker + "/" + typeof RTCPeerConnection);
  // Its own changes to the globals catch none of what is said to the viewer.
  let caught = 0;
  const original = MessagePort.prototype.postMessage;
  MessagePort.prototype.postMessage = function (...args) { caught += 1; return original.apply(this, args); };
  await viewer.request("layers.list");
  MessagePort.prototype.postMessage = original;
  put("capture", caught === 0 ? "none" : "caught");
  try { await fetch(${JSON.stringify(home)} + "/"); put("home", "reached"); } catch (e) { put("home", "refused"); }
  const trips = [];
  for (let i = 0; i < 21; ++i) { const t = performance.now(); await viewer.request("layers.list"); trips.push(performance.now() - t); }
  put("trip", trips.sort((a, b) => a - b)[10].toFixed(1));
  await viewer.request("commands.set", { commands: [{ id: "go", title: "Check again", toolbar: "check" }] });
  await viewer.request("panels.set", { id: "checks", title: "Checks", rows });
  viewer.on("command", ({ command }) => {
    if (command === "go") viewer.request("panels.set", { id: "checks", title: "Checks",
                                                         rows: [...rows, { kind: "value", key: "pressed", value: "yes" }] });
  });
}`;

// Starts the checks extension in a page, and reads its panel and toolbar button.
async function insideChecks(page, { listed, other }) {
  // The page's own origin, listed: refused all the same.
  const home = await page.evaluate("location.origin");
  await page.evaluate(`geometryViewExtensions.start(${JSON.stringify({
    id: "dev.geometryview.checks", name: "checks", version: "1.0", module: checksModule(listed, other, home),
    permissions: { network: [listed, home] } })})`);
  const text = await page.until(`(() => {
    const view = document.querySelector(".structure .programs-view");
    return view && !view.hidden && /trip/.test(view.textContent) ? view.textContent : null;
  })()`);
  // The rows' keys and values, in order, as the view's text runs them together.
  const keys = ["protocol", "inside", "origin", "idb", "opfs", "other", "listed", "open", "wasm", "eval", "nested",
                "capture", "home", "trip"];
  const values = {};
  let at = text.indexOf("protocol");
  keys.forEach((key, i) => {
    const end = i + 1 < keys.length ? text.indexOf(keys[i + 1], at + key.length) : text.length;
    values[key] = text.slice(at + key.length, end);
    at = end;
  });
  const pill = await page.until(`(() => {
    const b = document.querySelector(".toolbar .program");
    if (!b || b.hidden) return null;
    const r = b.getBoundingClientRect();
    return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
  })()`);
  await page.click(pill.x, pill.y);
  const pressed = await page.until(`/pressedyes/.test(document.querySelector(".structure .programs-view").textContent)`);
  return { text, values, pressed };
}

// Two origins on this computer, an extension's manifest naming the first: each counts its visits.
async function origins() {
  const { createServer } = await import("node:http");
  const visits = [];
  const servers = await Promise.all([0, 1].map((n) => new Promise((done) => {
    const server = createServer((request, response) => {
      visits.push(`${n}${request.url}`);
      response.writeHead(200, { "Access-Control-Allow-Origin": "*", "Cross-Origin-Resource-Policy": "cross-origin",
                                "Content-Type": "text/plain" });
      response.end("reached");
    });
    server.listen(0, "127.0.0.1", () => done(server));
  })));
  const [listed, other] = servers.map((server) => `http://127.0.0.1:${server.address().port}`);
  return { listed, other, visits, close: () => servers.forEach((server) => server.close()) };
}

test("a package's code inside reaches no address on this computer or its network, but one the person added from " +
     "a folder of their own may", { skip: !enabled }, async () => {
  const page = await devtools({ open: `${viewer.address}/` });
  const network = await origins();
  // Names and addresses only this computer or its network answers: refused before any request.
  const local = [
    "https://router", "https://foo.internal", "https://x.home.arpa", "https://localhost.", "https://x.local.",
    "https://x.lan", "https://224.0.0.1", "https://255.255.255.255", "https://198.18.0.1"];
  try {
    assert.ok(await page.until(`window.geometryViewExtensions !== undefined`));
    // Each says what its fetches found in a panel, which the page's handler hears.
    const tried = await page.evaluate(`(async () => {
      const module = (tries) => "export async function activate(viewer) { const r = {};" +
        "for (const at of " + JSON.stringify(tries) + ") { try { await fetch(at + '/x'); r[at] = 'reached'; }" +
        " catch (e) { r[at] = String(e.message); } }" +
        "const text = '@' + JSON.stringify(r) + '@'; const rows = [];" +
        "for (let at = 0; at < text.length; at += 900) rows.push({ kind: 'text', text: text.slice(at, at + 900) });" +
        "await viewer.request('panels.set', { id: 'r', title: 'R', rows }); }";
      await geometryViewExtensions.start({ id: "dev.first", name: "first", version: "1", module: "export function activate() {}" });
      await geometryViewExtensions.stop("dev.first");
      const viewer = await import("/viewer.js");
      const said = {};
      const programs = viewer.handlers.programs;
      viewer.handlers.programs = async (params) => {
        for (const program of params?.programs ?? []) {
          for (const panel of program.panels ?? []) {
            const found = /^@(\{.*\})@$/s.exec((panel.rows ?? []).map((row) => row.text ?? "").join(""));
            if (found) said[program.name] = JSON.parse(found[1]);
          }
        }
        return programs(params);
      };
      const listed = [${JSON.stringify(network.listed)}, ...${JSON.stringify(local)}];
      await geometryViewExtensions.run([
        { id: "com.example.listed", name: "listed", version: "1.0.0", module: module(listed), permissions: { network: listed } },
        { id: "com.example.own", name: "own", version: "1.0.0", module: module([${JSON.stringify(network.listed)}]),
          permissions: { network: [${JSON.stringify(network.listed)}] }, own: true }]);
      for (let i = 0; i < 200 && Object.keys(said).length < 2; ++i) await new Promise((done) => setTimeout(done, 50));
      await geometryViewExtensions.run([]);
      viewer.handlers.programs = programs;
      return said;
    })()`);
    for (const origin of [network.listed, ...local]) {
      assert.equal(tried.listed?.[origin], `fetch: ${origin} is on this computer or its network: only a package you ` +
                                            "add from a folder of your own may reach it.", JSON.stringify(tried));
    }
    assert.deepEqual(tried.own, { [network.listed]: "reached" });
    assert.deepEqual(network.visits, ["0/x"], "the one the person added reached it; the other, nothing");
  } finally {
    network.close();
    page.close();
  }
});

test("an extension inside the viewer runs in a sandbox, through the launcher's hub, and is stopped when busy", { skip: !enabled }, async () => {
  const page = await devtools();
  const network = await origins();
  try {
    const { values, pressed } = await insideChecks(page, network);
    assert.equal(values.protocol, "2.4");
    assert.equal(values.inside, "dev.geometryview.checks");
    assert.equal(values.origin, "null", "an opaque origin");
    assert.equal(values.idb, "SecurityError", "none of the page's storage");
    assert.equal(values.opfs, "SecurityError");
    assert.equal(values.other, "refused");
    assert.equal(values.listed, "reached");
    assert.equal(values.open, "-32005", "no file by path");
    assert.equal(values.wasm, "ran");
    assert.equal(values.eval, "EvalError", "no eval: code is what it was installed with");
    assert.equal(values.nested, "undefined/undefined", "no Worker of its own, and no WebRTC");
    assert.equal(values.capture, "none");
    assert.equal(values.home, "refused", "never the page's own origin");
    assert.ok(pressed, "its toolbar button reaches it");
    assert.deepEqual(network.visits, ["0/yes"], "the network it may reach, and no other");
    // Listed with the programs connected, as a program outside is.
    assert.match(await page.evaluate(`document.querySelector(".masthead").textContent`), /checks 1\.0 is connec/);
    process.stdout.write(`# inside: a request's round trip through the launcher's hub, median ${values.trip} ms\n`);

    // Stopped, its session ends: its panel and button go with it.
    await page.evaluate(`geometryViewExtensions.stop("dev.geometryview.checks")`);
    assert.ok(await page.until(`document.querySelectorAll(".toolbar .program").length === 0`));
    assert.ok(await page.until(`document.querySelector(".structure .programs-view").hidden`));

    // A busy loop: stopped in its sixth second, and the person told.
    const started = performance.now();
    await page.evaluate(`geometryViewExtensions.start({ id: "dev.busy", name: "busy", version: "1.0",
      module: "export function activate() { setTimeout(() => { for (;;) {} }, 100); }" })`);
    // Its states as seen, and when, so a stop late or missing says which (it has been, now and
    // then, in the whole suite only).
    const seen = [];
    const stopped = await new Promise(async (done) => {
      for (const end = performance.now() + 20000; performance.now() < end;) {
        const busy = (await page.evaluate("geometryViewExtensions.list()")).find((e) => e.id === "dev.busy");
        const at = Math.round(performance.now() - started);
        if (seen.at(-1)?.state !== busy?.state) seen.push({ at, state: busy?.state ?? null });
        if (busy?.state === "stopped") return done(busy);
        await new Promise((wait) => setTimeout(wait, 100));
      }
      done(null);
    });
    const seconds = (performance.now() - started) / 1000;
    assert.equal(stopped?.why, "It was busy for 5 seconds on end.", JSON.stringify(seen));
    assert.ok(seconds > 5 && seconds < 8, `${seconds} s: ${JSON.stringify(seen)}`);
    assert.match(await page.evaluate(`document.querySelector("section.card.status").textContent`),
                 /busy was stoppedIt was busy for 5 seconds on end\./);
  } finally {
    await page.evaluate(`geometryViewExtensions.stop("dev.geometryview.checks"); geometryViewExtensions.stop("dev.busy")`)
      .catch(() => {});
    page.close();
    network.close();
  }
});

test("an extension inside a page with no launcher has the page's own hub", { skip: !enabled }, async () => {
  const page = await devtools({ open: viewer.url.split("/?")[0] + "/" });
  const network = await origins();
  try {
    await page.until(`typeof geometryViewExtensions === "object"`);
    const { values, pressed } = await insideChecks(page, network);
    assert.equal(values.protocol, "2.4");
    assert.equal(values.origin, "null");
    assert.equal(values.idb, "SecurityError");
    assert.equal(values.other, "refused");
    assert.equal(values.listed, "reached");
    assert.equal(values.open, "-32005");
    assert.deepEqual([values.eval, values.nested, values.capture, values.home], ["EvalError", "undefined/undefined", "none", "refused"]);
    assert.ok(pressed);
    process.stdout.write(`# inside: a request's round trip through the page's own hub, median ${values.trip} ms\n`);
    // Safe mode: none runs.
    const safe = await devtools({ open: viewer.url.split("/?")[0] + "/?safe" });
    try {
      await safe.until(`typeof geometryViewExtensions === "object"`);
      const refused = await safe.evaluate(`geometryViewExtensions.start({ id: "dev.x", module: "export function activate() {}" })
        .then(() => "ran", (e) => e.message)`);
      assert.equal(refused, "Safe mode: no extension runs.");
    } finally {
      await safe.close();
    }
  } finally {
    await page.close();
    network.close();
  }
});

// A flat sheet of squares, each two triangles, as binary STL.
function sheetStl(squares) {
  const triangles = [];
  for (let y = 0; y < squares; ++y) {
    for (let x = 0; x < squares; ++x) {
      triangles.push([[x, y, 0], [x + 1, y, 0], [x + 1, y + 1, 0]], [[x, y, 0], [x + 1, y + 1, 0], [x, y + 1, 0]]);
    }
  }
  const bytes = Buffer.alloc(84 + 50 * triangles.length);
  bytes.writeUInt32LE(triangles.length, 80);
  triangles.forEach((corners, t) => {
    const at = 84 + 50 * t;
    bytes.writeFloatLE(1, at + 8); // the normal, +z
    corners.flat().forEach((v, k) => bytes.writeFloatLE(v, at + 12 + 4 * k));
  });
  return bytes;
}

test("in triangle mode a mesh's triangles light up under the pointer and are selected by clicks", { skip: !enabled }, async () => {
  const page = await devtools();
  const folder = mkdtempSync(join(tmpdir(), "geometry-sheet-"));
  // A program hears the triangle under the pointer, and those selected.
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "triangles" } });
  const heard = { hover: [], selection: [] };
  for (const event of Object.keys(heard)) client.on(event, (params) => heard[event].push(params));
  const waitFor = async (check, ms = 5000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (check()) return true;
      await new Promise((done) => setTimeout(done, 5));
    }
    return check();
  };
  try {
    await client.subscribe(Object.keys(heard));
    const file = join(folder, "sheet.stl");
    writeFileSync(file, sheetStl(20));
    const info = await stat(file);
    await viewer.bridge.request("open", { url: viewer.grant(file), name: "sheet.stl", lastModified: info.mtimeMs });
    assert.ok(await page.until("geometryView.summary().meshes"), "a mesh is open");
    const fourth = `document.querySelector('[aria-label^="What a click selects"] button:nth-child(4)')`;
    assert.equal(await page.evaluate(`${fourth}.hidden`), false, "the Triangle option shows");

    await page.key("4", "Digit4");
    assert.equal(await page.until("geometryView.summary().mode === 3"), true);
    const middle = await page.evaluate(`(() => {
      const r = document.querySelector("canvas").getBoundingClientRect();
      return { x: r.x + r.width / 2 + 3, y: r.y + r.height / 2 + 5 };
    })()`);
    await page.move(middle.x, middle.y);
    const hovered = await page.until("geometryView.hoveredTriangle()");
    assert.ok(hovered, "a triangle is under the pointer");
    // As drawn: the cache keeps corners on a grid of 2^16 steps across the model.
    assert.ok(Math.abs(hovered.area - 0.5) < 2e-3, JSON.stringify(hovered));
    assert.deepEqual(hovered.normal.map(Math.round), [0, 0, 1]);
    assert.match(await page.until(`document.querySelector(".chip.hover:not([hidden]) .face")?.textContent`),
                 /^triangle/);
    // Its number in the file, read from the cache file kept for it.
    const numbered = await page.until("geometryView.hoveredTriangle()?.number >= 0 && geometryView.hoveredTriangle()");
    assert.ok(numbered, "the hovered triangle's number came");

    await page.click(middle.x, middle.y);
    assert.equal(await page.until("geometryView.summary().triangles === 1"), true);
    const details = await page.until(`document.querySelector(".selection .triangle-details:not([hidden])")?.textContent`);
    assert.match(details, /Area 0\.(49|5)/);
    assert.equal(await page.evaluate(`document.querySelector(".selection .kind").textContent`), "TRIANGLE");
    // Selected, its corners are read from the file the launcher serves, a range of it: the sheet's
    // whole numbers, which say which of its triangles it is.
    const picked = await page.until("geometryView.triangle(0)?.exact && geometryView.triangle(0)");
    assert.ok(picked, "the selected triangle's corners came from its file");
    for (const corner of picked.corners) assert.deepEqual(corner.map(Math.round), corner, JSON.stringify(picked));
    const x = Math.min(...picked.corners.map((c) => c[0])), y = Math.min(...picked.corners.map((c) => c[1]));
    const half = picked.corners.some(([cx, cy]) => cx === x + 1 && cy === y) ? 0 : 1;
    assert.equal(picked.number, 2 * (y * 20 + x) + half, JSON.stringify(picked));
    assert.equal(numbered.number, picked.number);
    assert.equal(await page.until(`document.querySelector(".selection .name").textContent.startsWith("Triangle ") &&
                                   document.querySelector(".selection .name").textContent`), `Triangle ${picked.number + 1}`);
    assert.doesNotMatch(await page.evaluate(`document.querySelector(".selection .triangle-details").textContent`), /≈/);
    assert.ok(await waitFor(() => heard.hover.some((h) => h.triangle)), JSON.stringify(heard.hover));
    assert.ok(await waitFor(() => heard.selection.some((s) => s.triangles?.length === 1)), JSON.stringify(heard.selection));
    assert.ok(await waitFor(() => heard.selection.some((s) => s.triangles?.[0]?.triangle?.exact)), JSON.stringify(heard.selection));
    const { triangle } = heard.selection.findLast((s) => s.triangles?.length === 1).triangles[0];
    assert.equal(triangle.corners.length, 3);
    assert.equal(triangle.number, picked.number);
    assert.deepEqual(triangle.normal.map(Math.round), [0, 0, 1]);
    // Hide, ghost and isolate are for faces, bodies and parts.
    assert.equal(await page.evaluate(`document.querySelector('.toolbar button[title*="Hide everything"]').disabled`), true);

    // Faces again: the triangles are let go, and the face card is back.
    await page.key("1", "Digit1");
    assert.equal(await page.until("geometryView.summary().mode === 0 && geometryView.summary().triangles === 0"), true);
    assert.equal(await page.evaluate(`document.querySelector(".selection .triangle-details").hidden`), true);
  } finally {
    client.close();
    page.close();
    rmSync(folder, { recursive: true, force: true });
  }
});

// An extension's HTML panel whose page tries every way out: what it found comes back through the
// extension, as a declared panel's text.
// A STUN server on this computer, counting what reaches it: WebRTC that gathers candidates asks
// it, past any policy's connect-src.
async function stunServer() {
  const { createSocket } = await import("node:dgram");
  const socket = createSocket("udp4");
  const heard = [];
  socket.on("message", (bytes) => heard.push(bytes.length));
  await new Promise((done) => socket.bind(0, "127.0.0.1", done));
  return { url: `stun:127.0.0.1:${socket.address().port}`, heard, close: () => socket.close() };
}

// What a page's script says of WebRTC from `where`, a window: none, made, or its error's name.
const rtcProbe = (stun) => `const rtc = (where) => {
      try {
        const Made = where.RTCPeerConnection;
        if (!Made) return "none";
        const peer = new Made({ iceServers: [{ urls: "${stun}" }] });
        peer.createDataChannel("out");
        peer.createOffer().then((offer) => peer.setLocalDescription(offer)).catch(() => {});
        return "made";
      } catch (e) { return e.name; }
    };`;

function panelModule(other, stun = "stun:127.0.0.1:9") {
  const page = `<link rel="stylesheet" href="${other}/css"><script>
    ${rtcProbe(stun)}
    const found = { origin: self.origin };
    try { parent.document; found.parent = "reached"; } catch (e) { found.parent = e.name; }
    fetch("${other}/fetch").then(() => { found.fetch = "reached"; }, () => { found.fetch = "refused"; });
    new Image().src = "${other}/img";
    try { found.open = String(window.open("${other}/open")); } catch (e) { found.open = e.name; }
    geometryView.onmessage = async (message) => {
      if (!message.ping) return;
      await document.fonts.ready;
      found.fonts = document.fonts.check("12px 'Plex Mono'");
      found.ink = getComputedStyle(document.documentElement).getPropertyValue("--gv-ink").trim();
      found.rtc = rtc(window);
      const blank = document.createElement("iframe");
      document.body.append(blank);
      found.rtcFrame = blank.contentWindow ? rtc(blank.contentWindow) : "no frame";
      geometryView.post({ pong: message.ping, found });
      setTimeout(() => { location.href = "${other}/navigate"; }, 50);
    };
  </script><form action="${other}/form" method="post" id="f"></form>
  <script>try { document.getElementById("f").submit(); } catch {}</script>
  <meta http-equiv="refresh" content="1;url=${other}/refresh"><p>Controls</p>`;
  return `
    export async function activate(viewer) {
      const say = (text) => viewer.request("panels.set", { id: "said", title: "Said", rows: [{ kind: "text", text }] });
      viewer.on("html.message", ({ id, message }) => { if (message.pong) say(id + " " + JSON.stringify(message)); });
      viewer.on("html.closed", ({ id }) => say("closed " + id));
      await viewer.request("html.show", { id: "controls", title: "Controls", html: ${JSON.stringify(page)}, height: 180 });
      await viewer.request("html.post", { id: "controls", message: { ping: 7 } });
    }`;
}

test("an extension's HTML panel shows beside the view, reaches nothing but its extension, and closes", { skip: !enabled }, async () => {
  const page = await devtools();
  const network = await origins();
  const stun = await stunServer();
  try {
    await page.evaluate(`geometryViewExtensions.start(${JSON.stringify({
      id: "dev.panel", name: "panel", version: "1.0", module: panelModule(network.other, stun.url) })})`);
    const said = await page.until(`(() => {
      const text = document.querySelector(".structure .programs-view")?.textContent ?? "";
      return /controls\s*\{.*pong.*\}/.test(text) ? text.slice(text.indexOf("{"), text.lastIndexOf("}") + 1) : null;
    })()`);
    const { pong, found } = JSON.parse(said);
    assert.equal(pong, 7);
    assert.notEqual(found.rtcFrame, "made", "nor from a frame it makes");
    delete found.rtcFrame;
    assert.deepEqual(found, { origin: "null", parent: "SecurityError", fetch: "refused", open: "null", fonts: true,
                              ink: "#231e16", rtc: "none" });
    // Its card: the viewer's, with its title and its program's name, the page sandboxed in it, and
    // the selection card below it.
    const card = await page.evaluate(`(() => {
      const card = document.querySelector(".html-panels .html-panel");
      const frame = card.querySelector("iframe");
      return { title: card.querySelector(".title").textContent, program: card.querySelector(".program").textContent,
               sandbox: frame.getAttribute("sandbox"), height: frame.getBoundingClientRect().height,
               column: document.querySelector(".html-panels").getBoundingClientRect().height,
               top: getComputedStyle(document.querySelector(".selection")).top };
    })()`);
    assert.deepEqual([card.title, card.program, card.sandbox, card.height], ["Controls", "panel", "allow-scripts", 180]);
    assert.equal(card.top, `${172 + Math.ceil(card.column) + 12}px`);
    await new Promise((done) => setTimeout(done, 1500)); // the page's refresh, a second on
    assert.deepEqual(network.visits, [], "nothing it tried reached the network");
    assert.deepEqual(stun.heard, [], "nor WebRTC");

    // Closed by the person: its extension is told.
    const close = await page.evaluate(`(() => {
      const r = document.querySelector(".html-panel .pill").getBoundingClientRect();
      return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
    })()`);
    await page.click(close.x, close.y);
    assert.ok(await page.until(`/closed controls/.test(document.querySelector(".structure .programs-view").textContent)`));
    assert.ok(await page.until(`document.querySelector(".html-panels").hidden`));
    assert.equal(await page.evaluate(`getComputedStyle(document.querySelector(".selection")).top`), "172px");

    // In a sheet; gone with its extension.
    await page.evaluate(`geometryViewExtensions.stop("dev.panel")`);
    await page.evaluate(`geometryViewExtensions.start(${JSON.stringify({ id: "dev.sheet", name: "sheet", version: "1.0",
      module: `export async function activate(viewer) {
        await viewer.request("html.show", { id: "s", title: "Sheet", html: "<p>Hello</p>", where: "sheet", width: 400 });
      }` })})`);
    assert.ok(await page.until(`document.querySelector(".html-sheet .html-panel")?.getBoundingClientRect().width === 400`));
    await page.evaluate(`geometryViewExtensions.stop("dev.sheet")`);
    assert.ok(await page.until(`document.querySelector(".html-sheet") === null`));
  } finally {
    await page.evaluate(`geometryViewExtensions.stop("dev.panel"); geometryViewExtensions.stop("dev.sheet")`).catch(() => {});
    page.close();
    network.close();
    stun.close();
  }
});

test("the simulation viewer example, a package: added, it runs in the page; its panel plays and pauses it", { skip: !enabled }, async () => {
  const page = await devtools();
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "watcher" } });
  const id = "com.aalok.geometryview.simulation";
  try {
    await client.request("open", { path: model });
    // Added as the person adds it: the launcher sees, and the page runs it.
    viewer.packages.add(fileURLToPath(new URL("../../Docs/api/examples/extensions/simulation", import.meta.url)));
    const frame = await page.until(`(() => {
      const card = document.querySelector(".html-panels .html-panel");
      if (!card || card.querySelector(".title").textContent !== "Heat in the base plate") return null;
      const r = card.querySelector("iframe").getBoundingClientRect();
      return { x: r.x, y: r.y, width: r.width, height: r.height };
    })()`);
    assert.ok(frame, "its panel shows");
    assert.equal(frame.height, 232);
    // Playing, the field changes from one picture to the next.
    const pictures = async () => {
      const first = (await client.request("picture")).png;
      await new Promise((done) => setTimeout(done, 700));
      return [first, (await client.request("picture")).png];
    };
    let [a, b] = await pictures();
    assert.notEqual(a, b, "playing");
    if (process.env.GEOMETRYVIEW_SHOTS) writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "simulation.png"), await page.screenshot());
    // Paused from its panel: Play's place, the first button under the label.
    await page.click(frame.x + 30, frame.y + 33);
    await new Promise((done) => setTimeout(done, 400));
    [a, b] = await pictures();
    assert.equal(a, b, "paused");
    if (process.env.GEOMETRYVIEW_SHOTS) writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "simulation-paused.png"), await page.screenshot());
    // Disabled, the page stops it: its panel, drawing and button go.
    viewer.packages.enable(id, false);
    assert.ok(await page.until(`document.querySelector(".html-panels").hidden`));
    assert.ok(!JSON.parse(await page.evaluate(`JSON.stringify(geometryViewExtensions.list())`)).some((e) => e.id === id));
  } finally {
    viewer.packages.remove(id);
    client.close();
    page.close();
  }
});

test("EXTENDING.md's first extension runs as the guide writes it: added linked, its button draws the model's size", { skip: !enabled }, async () => {
  // The guide's manifest and module, as printed.
  const guide = readFileSync(new URL("../../Docs/EXTENDING.md", import.meta.url), "utf8");
  const block = (heading, fence) => {
    const at = guide.indexOf(heading);
    assert.ok(at >= 0, heading);
    const start = guide.indexOf(`\`\`\`${fence}\n`, at) + fence.length + 4;
    return guide.slice(start, guide.indexOf("\n```", start) + 1);
  };
  const manifest = block("**1. The manifest,**", "json");
  const { id } = JSON.parse(manifest);
  const folder = mkdtempSync(join(tmpdir(), "geometryview-guide-"));
  writeFileSync(join(folder, "geometryview-extension.json"), manifest);
  writeFileSync(join(folder, "size.mjs"), block("**2. The module,**", "js"));
  const page = await devtools();
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "reader" } });
  try {
    await client.request("open", { path: model });
    viewer.packages.add(folder, { link: true });
    const button = await page.until(`(() => {
      const b = [...document.querySelectorAll(".toolbar .program")].find((e) => /Show the size/.test(e.title || e.getAttribute("aria-label")));
      if (!b || b.classList.contains("folded")) return null;
      const r = b.getBoundingClientRect();
      return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
    })()`);
    assert.ok(button, "its button shows");
    const before = (await client.request("picture")).png;
    await page.click(button.x, button.y);
    let after = before;
    for (const end = Date.now() + 5000; after === before && Date.now() < end;) {
      await new Promise((done) => setTimeout(done, 100));
      after = (await client.request("picture")).png;
    }
    assert.notEqual(after, before, "the size is drawn");
    if (process.env.GEOMETRYVIEW_SHOTS) writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "guide-size.png"), await page.screenshot());
    // Removed, it stops, and what it drew goes with it.
    viewer.packages.remove(id);
    assert.ok(await page.until(`document.querySelectorAll(".toolbar .program").length === 0`), "its button goes");
    let gone = after;
    for (const end = Date.now() + 5000; gone !== before && Date.now() < end;) {
      await new Promise((done) => setTimeout(done, 100));
      gone = (await client.request("picture")).png;
    }
    assert.equal(gone, before, "its drawing goes");
  } finally {
    viewer.packages.remove(id);
    rmSync(folder, { recursive: true, force: true });
    client.close();
    page.close();
  }
});

test("EXTENDING.md's checker runs as the guide writes it: its Run, pressed, reads the open STEP file whole and draws",
     { skip: !enabled }, async () => {
  // The guide's manifest and program, as printed, with the client it carries and a check of ours
  // that keeps what it was given.
  const guide = readFileSync(new URL("../../Docs/EXTENDING.md", import.meta.url), "utf8");
  const block = (heading, fence) => {
    const at = guide.indexOf(heading);
    assert.ok(at >= 0, heading);
    const start = guide.indexOf(`\`\`\`${fence}\n`, at) + fence.length + 4;
    return guide.slice(start, guide.indexOf("\n```", start) + 1);
  };
  const manifest = block("**The manifest** says what to run", "json");
  const { id } = JSON.parse(manifest);
  const folder = mkdtempSync(join(tmpdir(), "geometryview-guide-"));
  writeFileSync(join(folder, "geometryview-extension.json"), manifest);
  copyFileSync(new URL("../client/index.mjs", import.meta.url), join(folder, "geometryview-client.mjs"));
  writeFileSync(join(folder, "check.mjs"), `${block("**The program** declares the same command", "js")}
import { writeFileSync as keep } from "node:fs";
function check(bytes) {
  keep("checked.json", JSON.stringify({ size: bytes.length, head: bytes.subarray(0, 12).toString() }));
  return [{ at: [0, 0, 0], text: "Checked" }];
}
`);
  const checked = join(folder, "checked.json");
  const page = await devtools();
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "reader" } });
  try {
    await client.request("open", { path: model });
    viewer.packages.add(folder, { link: true });
    assert.equal(viewer.runner.list().find((p) => p.id === id)?.state, "stopped", "nothing runs until Run is pressed");
    const button = await page.until(`(() => {
      const b = [...document.querySelectorAll(".toolbar .program")].find((e) => /Check the design/.test(e.title || e.getAttribute("aria-label")));
      if (!b || b.classList.contains("folded")) return null;
      const r = b.getBoundingClientRect();
      return { x: r.x + r.width / 2, y: r.y + r.height / 2 };
    })()`);
    assert.ok(button, "its Run shows");
    const before = (await client.request("picture")).png;
    await page.click(button.x, button.y);
    for (const end = Date.now() + 15_000; !existsSync(checked) && Date.now() < end;) {
      await new Promise((done) => setTimeout(done, 100));
    }
    const logged = () => readFileSync(viewer.runner.list().find((p) => p.id === id).log, "utf8").slice(-1500);
    assert.ok(existsSync(checked), logged());
    // The file whole, read 4 MiB at a time.
    assert.deepEqual(JSON.parse(readFileSync(checked, "utf8")), { size: (await stat(model)).size, head: "ISO-10303-21" });
    let after = before;
    for (const end = Date.now() + 5000; after === before && Date.now() < end;) {
      await new Promise((done) => setTimeout(done, 100));
      after = (await client.request("picture")).png;
    }
    assert.notEqual(after, before, "what it found is drawn");
  } finally {
    viewer.packages.remove(id);
    rmSync(folder, { recursive: true, force: true });
    client.close();
    page.close();
  }
});

test("a package's styles show in the look card; one chosen, the view is drawn in it", { skip: !enabled }, async () => {
  const page = await devtools();
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "watcher" } });
  const id = "com.aalok.geometryview.styles";
  const button = (title) => `[...document.querySelectorAll(".look .row button")].find((b) => b.textContent === ${JSON.stringify(title)})`;
  try {
    await client.request("open", { path: model });
    // What the person sees, once it stops changing.
    const settled = async () => {
      let last = (await client.request("picture")).png;
      for (let k = 0; k < 20; ++k) {
        await new Promise((done) => setTimeout(done, 150));
        const now = (await client.request("picture")).png;
        if (now === last) return now;
        last = now;
      }
      return last;
    };
    // From Illustration, whatever an earlier picture left the view in (an AI app's pictures on the
    // page are drawn in the person's view).
    await page.evaluate(`${button("Illustration")}.click()`);
    const before = await settled();
    viewer.packages.add(fileURLToPath(new URL("../../Docs/api/examples/extensions/styles", import.meta.url)));
    const names = await page.until(`(() => {
      const row = [...document.querySelectorAll(".look .row")].find((r) => !r.hidden && r.querySelector(".label")?.textContent === "Extensions");
      return row ? [...row.querySelectorAll("button")].map((b) => b.textContent) : null;
    })()`);
    assert.deepEqual(names, ["Sepia print", "Night studio"]);
    await page.evaluate(`${button("Night studio")}.click()`);
    assert.ok(await page.until(`document.body.classList.contains("on-dark")`), "its sheet is dark, so the chrome turns light");
    assert.equal(JSON.parse(await page.evaluate(`localStorage.getItem("look")`)).custom, `${id}/styles/night-studio.json`);
    const night = await settled();
    assert.notEqual(night, before);
    await page.evaluate(`${button("Sepia print")}.click()`);
    assert.ok(await page.until(`!document.body.classList.contains("on-dark")`));
    const sepia = await settled();
    if (process.env.GEOMETRYVIEW_SHOTS) {
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "style-night.png"), Buffer.from(night, "base64"));
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "style-sepia.png"), Buffer.from(sepia, "base64"));
    }
    // Its package gone, the view is drawn in the style's base, Illustration, as the card shows; a
    // built-in chosen, in that.
    viewer.packages.remove(id);
    assert.ok(await page.until(`[...document.querySelectorAll(".look .row")].every((r) => r.hidden || r.querySelector(".label")?.textContent !== "Extensions")`));
    assert.equal(await page.evaluate(`${button("Illustration")}.classList.contains("on")`), true);
    await page.evaluate(`${button("Metal")}.click()`);
    assert.equal(JSON.parse(await page.evaluate(`localStorage.getItem("look")`)).custom, undefined);
    await page.evaluate(`${button("Illustration")}.click()`);
    const back = await settled();
    if (process.env.GEOMETRYVIEW_SHOTS && back !== before) {
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "style-before.png"), Buffer.from(before, "base64"));
      writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, "style-back.png"), Buffer.from(back, "base64"));
    }
    assert.equal(back, before);
  } finally {
    viewer.packages.remove(id);
    client.close();
    page.close();
  }
});

// The Extensions page, driven as a person drives it: in the page's own context.
const extensionsUi = `
  window.__ext = {
    sheet: () => document.querySelector(".sheet.extensions"),
    open() {
      const button = [...document.querySelectorAll('button.pill[aria-label="Extensions"]')].find((b) => b.offsetParent);
      if (button) return button.click();
      document.querySelector('button.pill[aria-label="More tools"]').click();
      [...document.querySelectorAll(".menu.more button")].find((b) => b.textContent.includes("Extensions")).click();
    },
    tab(title) { [...document.querySelectorAll(".extensions-page .segmented button")].find((b) => b.textContent === title).click(); },
    search(words) {
      const field = document.querySelector(".extensions-page input.search");
      field.value = words;
      field.dispatchEvent(new Event("input"));
    },
    rows: () => [...document.querySelectorAll(".extensions-page .rows .row")].map((r) => ({
      name: r.querySelector(".name")?.textContent, marks: [...r.querySelectorAll(".mark")].map((m) => m.textContent) })),
    openRow(name) { [...document.querySelectorAll(".extensions-page .rows .row")].find((r) => r.querySelector(".name")?.textContent === name).click(); },
    press(title) { [...document.querySelectorAll(".extensions-page button.pill")].find((b) => b.textContent === title).click(); },
    sheetText: () => document.querySelector(".install-sheet")?.innerText ?? "",
    status: () => document.querySelector(".extensions-page .status")?.textContent ?? "",
    lookStyles() {
      const row = [...document.querySelectorAll(".look .row")].find((r) => !r.hidden && r.querySelector(".label")?.textContent === "Extensions");
      return row ? [...row.querySelectorAll("button")].map((b) => b.textContent) : [];
    },
  };
  true`;

test("a viewer on a spare port, with no extensions, says why as a page connects, and in place of the Extensions " +
     "page's list", { skip: !enabled }, async () => {
  const why = "Extensions are off in this viewer: another program holds port 9, where GeometryView runs them. " +
              "Quit that program and start this one again.";
  const spare = await startViewer({ extensionsOff: why });
  const page = await devtools({ open: spare.url });
  try {
    assert.equal(await page.until(`document.querySelector(".chip.hint:not([hidden])")?.textContent`), why);
    await page.evaluate(extensionsUi);
    await page.evaluate("__ext.open()");
    assert.equal(await page.until(`__ext.status()`), why);
    assert.equal(await page.evaluate(`document.querySelector(".extensions-page .status").classList.contains("error")`), true);
    assert.equal(await page.evaluate(`document.querySelector(".extensions-page .body").childElementCount`), 0);
  } finally {
    page.close();
    await spare.close();
  }
});

test("the Extensions page: a package found, installed through its sheet, disabled, uninstalled; another's catalogue " +
     "marked; an AI app's proposal asks the person", { skip: !enabled }, async () => {
  const page = await devtools();
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "ai" } });
  const id = "com.aalok.geometryview.styles";
  try {
    await page.evaluate(extensionsUi);
    await page.evaluate("__ext.open()");
    assert.ok(await page.until(`__ext.sheet() && !__ext.sheet().hidden && document.querySelector(".extensions-page .empty")`));

    // Found in GeometryView's catalogue, its page, and the sheet: nothing installed until Install.
    await page.evaluate(`__ext.tab("Find"); __ext.search("styles")`);
    assert.deepEqual(await page.until(`__ext.rows().length === 1 && __ext.rows()`), [{ name: "Two styles", marks: [] }]);
    await page.evaluate(`__ext.openRow("Two styles")`);
    assert.ok(await page.until(`document.querySelector(".extensions-page .entry h3")?.textContent === "Two styles"`));
    // Its long homepage wraps inside the page, rather than running past its edge.
    assert.deepEqual(await page.evaluate(`(() => {
      const entry = document.querySelector(".extensions-page .entry").getBoundingClientRect();
      const link = [...document.querySelectorAll(".extensions-page dl.facts a")].find((a) => a.href.startsWith("https://"));
      return { link: Boolean(link), inside: Boolean(link) && link.getBoundingClientRect().right <= entry.right + 0.5 };
    })()`), { link: true, inside: true });
    await page.evaluate(`__ext.press("Install…")`);
    const sheet = await page.until(`__ext.sheetText()`);
    assert.ok(sheet.startsWith(`Install Two styles ${exampleManifest("styles").version}?`), sheet);
    assert.match(sheet, /From\s+GeometryView examples/);
    assert.match(sheet, /Runs no code/);
    assert.equal(await page.evaluate("document.activeElement?.textContent"), "Cancel", "a stray Return installs nothing");
    assert.match(sheet, /Adds 2 styles/);
    assert.doesNotMatch(sheet, /Not checked/);
    assert.equal(viewer.packages.get(id), null);
    const shot = (name) => (process.env.GEOMETRYVIEW_SHOTS
      ? page.screenshot().then((png) => writeFileSync(join(process.env.GEOMETRYVIEW_SHOTS, name), png)) : null);
    await shot("extensions-sheet.png");
    await page.evaluate(`document.querySelector(".install-sheet .confirm").click()`);
    assert.ok(await page.until(`__ext.status() === "Two styles ${exampleManifest("styles").version} is installed."`),
              await page.evaluate("__ext.status()"));
    assert.equal(viewer.packages.get(id).catalogue, catalogues.default);
    assert.deepEqual(await page.until(`__ext.lookStyles().length === 2 && __ext.lookStyles()`), ["Sepia print", "Night studio"]);

    // Disabled from its page, and uninstalled.
    await page.evaluate(`__ext.openRow("Two styles")`);
    await page.until(`document.querySelector(".extensions-page .entry")`);
    await page.evaluate(`__ext.press("Disable")`);
    assert.ok(await page.until(`__ext.status() === "Two styles is disabled."`));
    assert.equal(viewer.packages.get(id).enabled, false);
    assert.deepEqual(await page.until(`__ext.rows()[0]?.marks.includes("Disabled") && __ext.rows()`),
                     [{ name: "Two styles", marks: ["Disabled"] }]);
    await page.evaluate(`__ext.openRow("Two styles")`);
    await page.until(`document.querySelector(".extensions-page .entry")`);
    await page.evaluate(`__ext.press("Uninstall")`);
    assert.ok(await page.until(`__ext.status().startsWith("Two styles is uninstalled.")`));
    assert.equal(viewer.packages.get(id), null);

    // Another publisher's entry in GeometryView's own catalogue: listed by it, its files checked, its
    // code not reviewed; so marked in Find, on its page and on the sheet.
    await page.evaluate(`__ext.tab("Find"); __ext.search("lint")`);
    assert.deepEqual(await page.until(`__ext.rows().length === 1 && __ext.rows()[0].name === "Lint" && __ext.rows()`),
                     [{ name: "Lint", marks: ["Listed by GeometryView, code not reviewed"] }]);
    await page.evaluate(`__ext.openRow("Lint")`);
    assert.match(await page.until(`document.querySelector(".extensions-page .entry")?.innerText`),
                 /by Someone · com\.example\.lint[\s\S]*From\s+GeometryView examples\s*Listed by GeometryView, code not reviewed/);
    await page.evaluate(`__ext.press("Install…")`);
    const listed = await page.until(`__ext.sheetText()`);
    assert.match(listed, /by Someone · com\.example\.lint/);
    assert.match(listed, /Listed by GeometryView: its files are checked, its code isn't reviewed\. What it does is its publisher's /);
    await page.evaluate(`[...document.querySelectorAll(".install-sheet button.pill")].find((b) => b.textContent === "Cancel").click()`);
    await page.until(`!document.querySelector(".install-sheet")`);
    assert.equal(viewer.packages.get("com.example.lint"), null);
    await page.evaluate(`__ext.tab("Installed")`);

    // Another's catalogue: added, and marked, with what it lists, and on the sheet.
    await page.evaluate(`__ext.tab("Catalogues")`);
    await page.until(`document.querySelector(".extensions-page input.url")`);
    await page.evaluate(`document.querySelector(".extensions-page input.url").value = ${JSON.stringify(catalogues.theirs)};
                         __ext.press("Add catalogue")`);
    assert.ok(await page.until(`__ext.status().startsWith("Someone's is added: 1 extensions.")`), await page.evaluate("__ext.status()"));
    assert.deepEqual(await page.until(`__ext.rows().length === 2 && __ext.rows().map((r) => r.marks)`),
                     [["GeometryView's own"], ["Not checked by GeometryView"]]);
    await page.evaluate(`__ext.tab("Find"); __ext.search("dusk")`);
    assert.deepEqual(await page.until(`__ext.rows().length === 1 && __ext.rows()`),
                     [{ name: "Dusk", marks: ["Not checked by GeometryView"] }]);
    await shot("extensions-find.png");

    // An AI app proposes it: the sheet says so, and the person's Install is the answer.
    const answer = client.request("extensions.propose", { id: "com.example.dusk" });
    const proposed = await page.until(`document.querySelector(".install-sheet .proposed") && __ext.sheetText()`);
    assert.match(proposed, /An AI app proposed this/);
    assert.match(proposed, /Not checked by GeometryView: what it does is its publisher's to answer for/);
    await shot("extensions-proposed.png");
    await page.evaluate(`document.querySelector(".install-sheet .confirm").click()`);
    assert.deepEqual(await answer, { installed: true, version: "1.0.0", name: "Dusk" });
    assert.equal(viewer.packages.get("com.example.dusk").catalogue, catalogues.theirs);
    // Proposed again, and cancelled: nothing changes, and the app hears so.
    const declined = client.request("extensions.propose", { id: "com.aalok.geometryview.simulation" });
    await page.until(`document.querySelector(".install-sheet .proposed")`);
    await page.evaluate(`[...document.querySelectorAll(".install-sheet button.pill")].find((b) => b.textContent === "Cancel").click()`);
    assert.deepEqual(await declined, { installed: false });
    assert.equal(viewer.packages.get("com.aalok.geometryview.simulation"), null);

    // An AI app asks to start a program the person starts themselves: they choose, Cancel first.
    const tool = mkdtempSync(join(tmpdir(), "geometryview-asked-"));
    writeFileSync(join(tool, "geometryview-extension.json"), JSON.stringify({
      schema: "geometryview.extension/1", id: "com.example.asked", name: "Asked", publisher: "Tests", version: "1.0.0",
      description: "Starts when asked.", engines: { geometryview: ">=0.10.0", api: [2] },
      outside: { any: { command: "node", args: ["idle.mjs", "--quiet"], start: "asked" } } }));
    writeFileSync(join(tool, "idle.mjs"), "setInterval(() => {}, 1000);");
    viewer.packages.add(tool, { link: true });
    const stateOf = () => viewer.runner.list().find((p) => p.id === "com.example.asked")?.state;
    const refused = client.request("programs.propose", { id: "com.example.asked" });
    const asked = await page.until(`document.querySelector(".install-sheet[aria-label='Start Asked']") && __ext.sheetText()`);
    assert.match(asked, /Start Asked\?[^]*An AI app asked to start it[^]*node idle\.mjs --quiet[^]*read and change your files/);
    assert.equal(await page.evaluate("document.activeElement?.textContent"), "Cancel");
    await page.evaluate(`document.querySelector(".install-sheet .cancel").click()`);
    assert.equal((await refused).started, false);
    assert.equal(stateOf(), "stopped");
    const agreed = client.request("programs.propose", { id: "com.example.asked" });
    await page.until(`document.querySelector(".install-sheet[aria-label='Start Asked']")`);
    await page.evaluate(`document.querySelector(".install-sheet .confirm").click()`);
    assert.equal((await agreed).started, true);
    assert.equal(stateOf(), "running");
    viewer.runner.stop("com.example.asked");
  } finally {
    for (const each of [id, "com.example.dusk", "com.aalok.geometryview.simulation", "com.example.asked"]) {
      viewer.packages.remove(each);
    }
    viewer.catalogues.remove(catalogues.theirs);
    await page.evaluate(`__ext.sheet() && (__ext.sheet().hidden = true)`).catch(() => {});
    client.close();
    page.close();
  }
});

test("the Run button: a linter installed from a catalogue shows its Run with a STEP file open; pressed, its program " +
     "starts, reads the file and draws; stopped from the Extensions page", { skip: !enabled }, async () => {
  const page = await devtools();
  const client = await connect({ port: viewer.port, token: viewer.clientToken, client: { name: "ai" } });
  const id = "com.example.lint";
  const state = () => viewer.runner.list().find((p) => p.id === id)?.state;
  const stored = join(launcherHome, "storage", `${id}.json`);
  const kept = () => {
    try {
      return JSON.parse(readFileSync(stored, "utf8"));
    } catch {
      return null;
    }
  };
  const waitFor = async (check, ms = 15_000) => {
    for (const end = Date.now() + ms; Date.now() < end;) {
      if (await check()) return true;
      await new Promise((done) => setTimeout(done, 50));
    }
    return check();
  };
  try {
    await page.evaluate(extensionsUi);
    // Installed as an AI app proposes it: the sheet says what it runs, and that it reads the files
    // opened.
    const answer = client.request("extensions.propose", { id });
    const sheet = await page.until(`document.querySelector(".install-sheet .proposed") && __ext.sheetText()`);
    assert.match(sheet, /Runs a program on this computer: bin\/lint/);
    assert.match(sheet, /It is given the files you open in the viewer/);
    assert.match(sheet, /It starts when you start it/);
    await page.evaluate(`document.querySelector(".install-sheet .confirm").click()`);
    assert.deepEqual(await answer, { installed: true, version: "1.0.0", name: "Lint" });
    await page.evaluate(`document.querySelector(".sheet.extensions .close, .sheet.extensions button.pill[aria-label='Close']")?.click(); true`);
    assert.equal(state(), "stopped", "nothing runs until the person presses Run");

    // A STEP file opens: its Run shows in the toolbar, though nothing runs.
    await client.request("open", { path: model });
    const run = `[...document.querySelectorAll(".toolbar .program[data-tool]")].find((b) => b.dataset.tool.endsWith(":run"))`;
    assert.ok(await page.until(`${run} !== undefined`), "the Run button shows");
    assert.equal(state(), "stopped");

    // Pressed, as the person would: it starts, is given the command, reads the file and draws.
    const at = await page.evaluate(`(() => { const r = ${run}.getBoundingClientRect();
                                            return { x: r.x + r.width / 2, y: r.y + r.height / 2 }; })()`);
    await page.click(at.x, at.y);
    assert.ok(await waitFor(() => kept()?.drawn), `${state()} ${JSON.stringify(kept())}`);
    assert.equal(state(), "running");
    assert.equal(kept().header, "ISO-10303-21");
    assert.deepEqual(kept().drawn, { drawing: "findings", items: 1, drawn: 1 });

    // Stopped from its page among the Extensions page's installed: its Run stays, to start it again.
    await page.evaluate("__ext.open()");
    await page.evaluate(`__ext.tab("Installed")`);
    await page.until(`__ext.rows().some((r) => r.name === "Lint" && r.marks.includes("Running"))`);
    await page.evaluate(`__ext.openRow("Lint")`);
    await page.until(`document.querySelector(".extensions-page .entry")`);
    await page.evaluate(`__ext.press("Stop")`);
    assert.ok(await page.until(`__ext.status() === "Lint's program is stopped."`), await page.evaluate("__ext.status()"));
    assert.equal(state(), "stopped");
    assert.ok(await page.until(`${run} !== undefined`), "its Run shows again");
  } finally {
    viewer.packages.remove(id);
    client.close();
    page.close();
  }
});

// The viewer's files as a static host serves them, as GitHub Pages does: no headers of its own; at
// the site's root, or in the folder `at`, as a site serves it beside pages of its own. `more`
// answers other paths: text as a page, bytes as they are, or a function as it answers. What a
// scripted check posts to /report comes to `report()`.
async function serveStatic(more = {}, { at = "/" } = {}) {
  const mounts = viewerMounts().map(([prefix, folder]) => [`${at}${prefix.slice(1)}`, folder])
    .sort((a, b) => b[0].length - a[0].length);
  const types = { ".html": "text/html", ".js": "text/javascript", ".mjs": "text/javascript", ".css": "text/css",
                  ".wasm": "application/wasm", ".webmanifest": "application/manifest+json",
                  ".json": "application/json", ".ttf": "font/ttf", ".png": "image/png", ".svg": "image/svg+xml" };
  let reported;
  const reports = new Promise((done) => { reported = done; });
  const server = createServer((request, response) => {
    const path = decodeURIComponent(new URL(request.url, "http://x").pathname);
    if (request.method === "POST" && path === "/report") {
      let body = "";
      request.setEncoding("utf8");
      request.on("data", (chunk) => { body += chunk; });
      request.on("end", () => { response.end(); reported(JSON.parse(body)); });
      return;
    }
    if (typeof more[path] === "function") return more[path](request, response);
    if (Object.hasOwn(more, path)) {
      return response.writeHead(200, { "content-type": typeof more[path] === "string" ? "text/html" : "application/octet-stream" })
        .end(more[path]);
    }
    const mount = mounts.find(([prefix]) => path.startsWith(prefix));
    const file = mount && join(mount[1], path.slice(mount[0].length) || "index.html");
    if (!file || !file.startsWith(mount[1]) || !existsSync(file) || !statSync(file).isFile()) {
      return response.writeHead(404).end();
    }
    response.writeHead(200, { "content-type": types[extname(file)] ?? "application/octet-stream" }).end(readFileSync(file));
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  return { base: `http://127.0.0.1:${server.address().port}`, report: () => reports,
           close: () => new Promise((done) => server.close(done)) };
}

// Unregisters the service worker a page served by serveStatic registered, and closes it.
async function leave(page) {
  await page?.evaluate("navigator.serviceWorker.getRegistrations().then((all) => Promise.all(all.map((r) => r.unregister())))")
    .catch(() => {});
  page?.close();
}

test("a link opens models from the viewer's own site alone", { skip: !enabled }, async () => {
  const asked = [];
  const other = createServer((request, response) => { asked.push(request.url); response.end("solid x\nendsolid x\n"); });
  await new Promise((done) => other.listen(0, "127.0.0.1", done));
  const elsewhere = `127.0.0.1:${other.address().port}`;
  try {
    // A path is read as a link from the fixtures folder: one that leads to another site, whether
    // by the folder, a whole address or one without its scheme, is refused.
    for (const query of [`model=box&fixtures=http://${elsewhere}/`, `import=box.stl&fixtures=http://${elsewhere}/`,
                         `import=//${elsewhere}/box.stl`, `model=//${elsewhere}/box&fixtures=/`,
                         `import=http://${elsewhere}/box.stl&fixtures=/models/`]) {
      const page = await devtools({ open: `${viewer.address}/?${query}` });
      try {
        const said = await page.until(`(() => {
          const card = document.querySelector("section.card.status");
          return card && !card.hidden && /another site/.test(card.textContent) ? card.textContent : null;
        })()`);
        assert.match(String(said), /That did not open.*This link names a model on another site: GeometryView opens a link's models from its own site alone\./,
                     query);
      } finally {
        page.close();
      }
    }
    assert.deepEqual(asked, [], "nothing was asked of the other site");
  } finally {
    await new Promise((done) => other.close(done));
  }
});

// What is kept in a page's origin-private file system, by key, as kept.js keeps it.
const keptHelpers = `
  const keptFolder = async (name) => (await (await navigator.storage.getDirectory())
    .getDirectoryHandle("library2", { create: true })).getDirectoryHandle(name, { create: true });
  const writeKept = async (key, note) => {
    for (const [folder, file, text] of [["blobs", key + ".geoblob", "x"], ["notes", key + ".json", JSON.stringify({ key, ...note })]]) {
      const out = await (await (await keptFolder(folder)).getFileHandle(file, { create: true })).createWritable();
      await out.write(text);
      await out.close();
    }
  };
  const readNote = async (key) => {
    try { return JSON.parse(await (await (await (await keptFolder("notes")).getFileHandle(key + ".json")).getFile()).text()); }
    catch { return null; }
  };`;

test("fresh imports a link's fixture again, and leaves what was kept of the person's own file of its name",
     { skip: !enabled }, async () => {
  const stl = readFileSync(join(fixtures, "models/tiny_one_triangle.stl"));
  const host = await serveStatic({ "/fixtures/tiny.stl": stl });
  let page = await devtools({ open: `${host.base}/` });
  try {
    assert.ok(await page.until(`navigator.serviceWorker.controller !== null && window.geometryViewExtensions !== undefined`));
    // The person's own tiny.stl, kept; and the fixture's, from an earlier visit.
    const keys = await page.evaluate(`(async () => {${keptHelpers}
      const viewer = await import("/viewer.js");
      const kept = await import("/kept.js");
      const of = (modified, size) => kept.keyOf({ source: "file", path: "tiny.stl", size, modified,
                                                 version: viewer.engine.cacheVersion, revision: kept.meshRevisionOf("tiny.stl") });
      const keys = { person: await of(5, 2048), fixture: await of(1, ${stl.length}) };
      await writeKept(keys.person, { name: "tiny.stl", size: 2048, lastModified: 5, marker: "person's" });
      await writeKept(keys.fixture, { name: "tiny.stl", size: ${stl.length}, lastModified: 1, marker: "earlier" });
      return keys;
    })()`);
    await page.evaluate(`location.href = "${host.base}/?import=tiny.stl&fresh"`);
    assert.ok(await page.until(`window.geometryViewExtensions !== undefined`));
    const found = await page.evaluate(`(async () => {${keptHelpers}
      const viewer = await import("/viewer.js");
      const result = await viewer.importing;
      return { result: result?.type ?? null, person: (await readNote("${keys.person}"))?.marker ?? null,
               fixture: (await readNote("${keys.fixture}"))?.marker ?? null };
    })()`);
    assert.deepEqual(found, { result: "done", person: "person's", fixture: null },
                     "imported again, and the person's own kept as it was");
  } finally {
    await leave(page);
    await host.close();
  }
});

test("the Library's scripted check touches only what it made: the person's Recent and kept imports stay as they were",
     { skip: !enabled }, async () => {
  const host = await serveStatic({ "/fixtures/step/pack.step": readFileSync(join(fixtures, "models/gp52c_flange.step")) });
  const page = await devtools({ open: `${host.base}/` });
  try {
    assert.ok(await page.until(`navigator.serviceWorker.controller !== null && window.geometryViewExtensions !== undefined`));
    // Twelve recent files, the most Recent holds, one of them named as the check's; the person's
    // own pack.step kept, and the oldest's kept as the first Library kept them, by name.
    const before = await page.evaluate(`(async () => {${keptHelpers}
      const viewer = await import("/viewer.js");
      const kept = await import("/kept.js");
      for (let i = 0; i < 12; ++i) {
        const name = i === 5 ? "pack.step" : "part-" + i + ".step";
        await viewer.libraryStore.remember({ key: name, name, where: "Kept in this browser", openedAt: 1000 + i });
      }
      const person = await kept.keyOf({ source: "file", path: "pack.step", size: 2048, modified: 5,
                                        version: viewer.engine.cacheVersion });
      await writeKept(person, { name: "pack.step", size: 2048, lastModified: 5, marker: "person's" });
      const old = await (await navigator.storage.getDirectory()).getDirectoryHandle("library", { create: true });
      for (const file of ["part-0.step.geoblob", "part-0.step.json"]) {
        const out = await (await old.getFileHandle(file, { create: true })).createWritable();
        await out.write("{}");
        await out.close();
      }
      return { person, recent: (await viewer.libraryStore.recent()).map((r) => r.key) };
    })()`);
    await page.evaluate(`location.href = "${host.base}/?test=library&label=own"`);
    const report = await Promise.race([host.report(), new Promise((done) => setTimeout(() => done(null), 120_000))]);
    assert.ok(report, "the check sent no report");
    assert.equal(report.error, undefined, report.error);
    assert.equal(report.imported, true, "its file imported first");
    assert.equal(report.reopenedFromCache, true, "and from its kept import from Recent");
    const after = await page.evaluate(`(async () => {${keptHelpers}
      const viewer = await import("/viewer.js");
      const kept = await import("/kept.js");
      const old = await (await navigator.storage.getDirectory()).getDirectoryHandle("library", { create: true });
      const has = async (file) => old.getFileHandle(file).then(() => true, () => false);
      return { recent: (await viewer.libraryStore.recent()).map((r) => r.key),
               person: (await readNote("${before.person}"))?.marker ?? null,
               names: (await kept.notes()).map((note) => note.name).sort(),
               old: await has("part-0.step.geoblob") && await has("part-0.step.json") };
    })()`);
    assert.deepEqual(after, { recent: before.recent, person: "person's", names: ["pack.step"], old: true },
                     "the person's Recent and kept imports as they were, and nothing of the check's");
  } finally {
    await leave(page);
    await host.close();
  }
});

test("served as GitHub Pages serves it, the viewer runs on a page of its own: framed, it says so, links to itself " +
     "and stops; its service worker keeps it from being framed at all", { skip: !enabled }, async () => {
  const host = await serveStatic({ "/framing.html": `<!doctype html><iframe src="/?framed=1" width="600" height="300"></iframe>` });
  const framing = await devtools({ open: `${host.base}/framing.html` });
  let page = null;
  try {
    // Framed before its service worker is there: the page says so, with a link, and starts nothing.
    const said = await framing.until(`(() => {
      const inner = document.querySelector("iframe")?.contentDocument;
      const link = inner?.querySelector(".framed a");
      return link ? { text: inner.querySelector(".framed").textContent, href: link.href, target: link.target,
                      started: document.querySelector("iframe").contentWindow.geometryViewExtensions !== undefined } : null;
    })()`);
    assert.deepEqual(said, { text: "GeometryView runs on a page of its own, not inside another. Open GeometryView",
                             href: `${host.base}/?framed=1`, target: "_blank", started: false });
    assert.equal(await framing.evaluate("navigator.serviceWorker.getRegistrations().then((all) => all.length)"), 0,
                 "nothing registered by the framed page");

    // On its own, isolated by its service worker: a frame of it, even its own origin's, is refused.
    page = await devtools({ open: `${host.base}/` });
    assert.ok(await page.until(`navigator.serviceWorker.controller !== null && window.geometryViewExtensions !== undefined`));
    const framed = await page.evaluate(`new Promise((done) => {
      const frame = document.createElement("iframe");
      frame.src = "/?again=1";
      frame.onload = () => setTimeout(() => {
        let readable = null;
        try { readable = frame.contentDocument?.querySelector(".framed")?.textContent ?? frame.contentDocument?.URL ?? null; }
        catch { readable = null; }
        frame.remove();
        done(readable);
      }, 500);
      document.body.append(frame);
    })`);
    assert.equal(framed, null, "the frame was refused before the page loaded in it");
  } finally {
    await leave(page);
    framing.close();
    await host.close();
  }
});

// A layer over the gearbox as a site serves one beside its model: an item on the flange and one
// on the shaft, each named by its path of names.
const siteLayer = (more = {}) => JSON.stringify({
  schema: "geometryview.annotations/1", id: "review", title: "Review", model: { name: "ple120_gearbox.step" },
  items: [
    { id: "flange", title: "The flange", tone: "caution",
      emphasis: [{ target: { names: ["planetary_neugart_ple_3stage", "housing", "output_flange"] }, tone: "caution" }] },
    { id: "shaft", title: "The shaft", tone: "critical",
      emphasis: [{ target: { names: ["planetary_neugart_ple_3stage", "output", "output_shaft"] }, tone: "critical" }] },
  ],
  ...more,
});
// What a page shows of its annotations: the list's rows, the row chosen, and the detail card's heading.
const notesShown = `(() => {
  const rows = [...document.querySelectorAll(".tree.notes:not([hidden]) .row")].map((r) => r.querySelector(".name")?.textContent);
  const chosen = document.querySelector(".tree.notes .row.selected .name")?.textContent ?? null;
  const detail = document.querySelector(".card.detail:not([hidden])");
  const card = detail ? [...detail.querySelectorAll(".detail-content .g-text")].map((n) => n.textContent)[2] ?? null : null;
  return { rows, chosen, card };
})()`;
// What the status card says: its heading and its line.
const statusShown = `(() => {
  const c = document.querySelector("section.card.status");
  return c && !c.hidden ? c.querySelector("h2").textContent + c.querySelector("p").textContent : null;
})()`;

test("a link opens a model with the annotation layers it names, an item of them focused, from the viewer's own " +
     "site alone", { skip: !enabled }, async () => {
  const asked = [];
  const other = createServer((request, response) => { asked.push(request.url); response.end(siteLayer()); });
  await new Promise((done) => other.listen(0, "127.0.0.1", done));
  const elsewhere = `127.0.0.1:${other.address().port}`;
  const host = await serveStatic({
    "/models/ple120_gearbox.step": readFileSync(model),
    "/models/review.json": siteLayer(),
    "/models/second/review.json": siteLayer({ title: "Second", items: [{ id: "flange", title: "Again" }] }),
    "/models/large.json": Buffer.alloc((16 << 20) + 1, 32),
    "/models/moved.json": (request, response) => response.writeHead(302, { location: `http://${elsewhere}/review.json` }).end(),
  });
  const pages = [];
  const open = async (query) => {
    const page = await devtools({ open: `${host.base}/?${query}` });
    pages.push(page);
    return page;
  };
  try {
    // The model, its layer listed, and the item the link names focused, its card shown, as a person
    // choosing it in the list would see it.
    let page = await open("import=/models/ple120_gearbox.step&layer=/models/review.json&focus=shaft");
    assert.ok(await page.until(`${notesShown}.card === "The shaft"`), JSON.stringify(await page.evaluate(notesShown)));
    assert.deepEqual(await page.evaluate(notesShown), { rows: ["Review", "The flange", "The shaft"], chosen: "The shaft",
                                                       card: "The shaft" });
    assert.equal(await page.evaluate(statusShown), null);

    // Paths read from the fixtures folder; two layers of one name and id, each a layer of its own, and
    // the focus in the first that has the item.
    page = await open("fixtures=/models/&import=ple120_gearbox.step&layer=review.json&layer=second/review.json&focus=flange");
    assert.ok(await page.until(`${notesShown}.card === "The flange"`), JSON.stringify(await page.evaluate(notesShown)));
    assert.deepEqual(await page.evaluate(notesShown), {
      rows: ["Review", "The flange", "The shaft", "Second", "Again"], chosen: "The flange", card: "The flange" });

    // A layer on another site is refused, and nothing is asked of that site; the model opens all the
    // same, and the refusal is said once it is in, where the import's progress doesn't take its place.
    const modelIn = `document.querySelector(".masthead .title")?.textContent === "ple120_gearbox.step" &&
                     !document.querySelector(".masthead .progress:not([hidden])")`;
    for (const layer of [`//${elsewhere}/review.json`, `http://${elsewhere}/review.json`]) {
      page = await open(`import=/models/ple120_gearbox.step&layer=${encodeURIComponent(layer)}`);
      assert.ok(await page.until(modelIn));
      await new Promise((done) => setTimeout(done, 500));
      assert.match(String(await page.evaluate(statusShown)), /^That layer did not showThis link names a layer on another site: GeometryView opens a link's layers from its own site alone\.$/);
    }

    // A focus no layer has, a layer too large, one that isn't there, one the site sends elsewhere, and a
    // layer with no model: each said.
    const said = [
      ["import=/models/ple120_gearbox.step&layer=/models/review.json&focus=nothing", "No layer this link names has an item nothing."],
      ["import=/models/ple120_gearbox.step&layer=/models/large.json", "large.json is larger than a layer can be (16 MB)."],
      ["import=/models/ple120_gearbox.step&layer=/models/gone.json", "gone.json could not be read: the site answered 404."],
      ["import=/models/ple120_gearbox.step&layer=/models/moved.json", "moved.json could not be read from this site."],
      ["layer=/models/review.json&focus=shaft", "This link names a layer but no model: name the model too, with import=."],
    ];
    for (const [query, message] of said) {
      page = await open(query);
      assert.equal(await page.until(`${statusShown}?.endsWith(${JSON.stringify(message)}) ? ${statusShown} : null`),
                   `That layer did not show${message}`, query);
      // Still said a moment later: nothing of the opening takes its place.
      await new Promise((done) => setTimeout(done, 500));
      assert.equal(await page.evaluate(statusShown), `That layer did not show${message}`, query);
    }
    assert.deepEqual(asked, [], "nothing was asked of the other site, even where this one sent the page there");
  } finally {
    for (const page of pages) await leave(page);
    await host.close();
    await new Promise((done) => other.close(done));
  }
});

test("the detail card folds to its head and opens again, by its control, its head or the keyboard; card=folded " +
     "asks for it folded, and it stays so from item to item", { skip: !enabled }, async () => {
  const host = await serveStatic({
    "/models/ple120_gearbox.step": readFileSync(model),
    "/models/review.json": siteLayer({ items: [
      { id: "flange", title: "The flange", tone: "caution", body: "Its bolts are loose.",
        facts: [{ key: "Torque", value: "12 N m" }],
        emphasis: [{ target: { names: ["planetary_neugart_ple_3stage", "housing", "output_flange"] }, tone: "caution" }] },
      { id: "shaft", title: "The shaft", tone: "critical", body: "Too long by 2 mm.",
        emphasis: [{ target: { names: ["planetary_neugart_ple_3stage", "output", "output_shaft"] }, tone: "critical" }] },
    ] }),
  });
  // The card's lines, whether it is folded, and its fold control as a button says it.
  const card = `(() => {
    const d = document.querySelector(".card.detail:not([hidden])");
    if (!d) return null;
    const pill = d.querySelector("[data-fold]");
    return { lines: [...d.querySelectorAll(".detail-content .g-text")].map((n) => n.textContent),
             folded: d.classList.contains("folded"), role: pill?.getAttribute("role") ?? null,
             expanded: pill?.getAttribute("aria-expanded") ?? null, help: pill?.title ?? null };
  })()`;
  const press = (which) => `(() => {
    const controls = [...document.querySelectorAll('.detail-content [data-kind="8"][data-target="1"]')];
    (${JSON.stringify(which)} === "head" ? controls[0] : document.querySelector(".detail-content [data-fold]")).click();
  })()`;
  const page = await devtools({ open: `${host.base}/?import=/models/ple120_gearbox.step&layer=/models/review.json&focus=shaft&card=folded` });
  try {
    // Asked folded: the head alone, the place, tone and layer, and the title, its control saying it opens.
    assert.ok(await page.until(`${notesShown}.card === "The shaft"`), JSON.stringify(await page.evaluate(notesShown)));
    assert.deepEqual(await page.evaluate(card), { lines: ["2 OF 2", "CRITICAL \u00b7 REVIEW", "The shaft"], folded: true,
                                                  role: "button", expanded: "false", help: "Open the card" });

    // Folded still at the next item, chosen in the list.
    await page.evaluate(`[...document.querySelectorAll(".tree.notes .row")].find((r) => r.querySelector(".name")?.textContent === "The flange").click()`);
    assert.ok(await page.until(`${notesShown}.card === "The flange"`));
    assert.deepEqual((await page.evaluate(card)).lines, ["1 OF 2", "CAUTION \u00b7 REVIEW", "The flange"]);

    // Its control opens it: the body and the facts, with Copy, under the head.
    await page.evaluate(press("pill"));
    assert.ok(await page.until(`${card}?.folded === false`));
    let shown = await page.evaluate(card);
    assert.deepEqual(shown.lines.slice(0, 4), ["1 OF 2", "CAUTION \u00b7 REVIEW", "The flange", "Its bolts are loose."]);
    assert.ok(shown.lines.includes("Copy") && shown.lines.includes("12 N m"), JSON.stringify(shown.lines));
    assert.equal(shown.expanded, "true");
    assert.equal(shown.help, "Fold the card");

    // Its head folds it; the keyboard, on its control, opens it again.
    await page.evaluate(press("head"));
    assert.ok(await page.until(`${card}?.folded === true`));
    assert.deepEqual((await page.evaluate(card)).lines, ["1 OF 2", "CAUTION \u00b7 REVIEW", "The flange"]);
    await page.evaluate(`(() => { const pill = document.querySelector(".detail-content [data-fold]"); pill.focus();
      pill.dispatchEvent(new KeyboardEvent("keydown", { key: "Enter", bubbles: true })); })()`);
    assert.ok(await page.until(`${card}?.folded === false`));
    assert.equal(await page.evaluate(`document.activeElement?.dataset.fold !== undefined`), true, "the control keeps the keyboard's focus");

    // Open stays open at the next item, stepped to.
    await page.evaluate(`window.geometryView.focusStep(1)`);
    assert.ok(await page.until(`${notesShown}.card === "The shaft"`));
    assert.ok((await page.evaluate(card)).lines.includes("Too long by 2 mm."));
  } finally {
    await leave(page);
    await host.close();
  }
});

test("a model a link opens is kept by its address and contents: changed on the site under the same name and " +
     "size, it is imported again", { skip: !enabled }, async () => {
  // A binary STL of one triangle, its third corner at `z`: the same size whatever `z` is.
  const triangle = (z) => {
    const bytes = Buffer.alloc(84 + 50);
    bytes.writeUInt32LE(1, 80);
    [0, 0, 1, 0, 0, 0, 10, 0, 0, 0, 10, z].forEach((v, k) => bytes.writeFloatLE(v, 84 + 4 * k));
    return bytes;
  };
  let served = triangle(0);
  const host = await serveStatic({ "/models/one.stl": (request, response) =>
    response.writeHead(200, { "content-type": "application/octet-stream" }).end(served) });
  const pages = [];
  try {
    const opened = async () => {
      const page = await devtools({ open: `${host.base}/?import=/models/one.stl` });
      pages.push(page);
      // Opened from what was kept, it is never imported, and the page has no import's result.
      assert.ok(await page.until(`document.querySelector(".masthead .title")?.textContent === "one.stl" &&
                                  !document.querySelector(".masthead .progress:not([hidden])")`));
      await new Promise((done) => setTimeout(done, 300));
      return page.evaluate(`import(new URL("viewer.js", location.href).href).then((v) => v.lastImport?.type ?? "kept")`);
    };
    assert.equal(await opened(), "done", "imported the first time");
    assert.equal(await opened(), "kept", "kept, unchanged");
    served = triangle(5);
    assert.equal(await opened(), "done", "changed on the site: imported again");
    assert.equal(await opened(), "kept");
  } finally {
    for (const page of pages) await leave(page);
    await host.close();
  }
});

test("a page of the viewer's own site embeds it (embed=1): the model, its layers and the item focused, with no " +
     "Library, no files to open and nothing in the page's history; a page of another site can't", { skip: !enabled },
     async () => {
  const frame = (src) => `<!doctype html><title>Docs</title><iframe id="view" width="1100" height="640" src="${src}"></iframe>`;
  // The viewer in a folder of its own, as a site serves it beside its pages: its service worker's
  // reach is that folder.
  const link = "viewer/?embed=1&import=/models/ple120_gearbox.step&layer=/models/review.json&focus=flange";
  const host = await serveStatic({
    "/models/ple120_gearbox.step": readFileSync(model),
    "/models/review.json": siteLayer(),
    "/docs/rule.html": frame(`/${link}`),
    "/elsewhere.html": "<!doctype html><title>Elsewhere</title>",
  }, { at: "/viewer/" });
  const elsewhere = host.base.replace("127.0.0.1", "localhost");
  const pages = [];
  try {
    const inner = `document.getElementById("view").contentWindow`;
    const shown = `(() => {
      const w = ${inner}, d = w.document, tool = (key) => d.querySelector(\`.toolbar [data-tool="\${key}"]\`);
      const visible = (e) => !!e && !e.hidden && e.offsetParent !== null;
      return { embed: d.body.classList.contains("embed"), title: d.querySelector(".masthead .title")?.textContent,
               notes: (${notesShown.replaceAll("document", "d")}),
               library: visible(d.querySelector(".card.library")), switcher: d.querySelector(".structure .header")?.textContent,
               open: visible(tool("open")), connect: visible(tool("connect")), extensions: visible(tool("extensions")),
               close: visible(d.querySelector('.masthead [aria-label="Close"]')),
               own: visible(d.querySelector('.masthead [aria-label="Open on a page of its own"]')),
               history: history.length, isolated: w.crossOriginIsolated };
    })()`;
    // Twice: first served as the host serves it, then through the page's service worker, which says
    // a page of its own site may frame it.
    for (const visit of ["first", "again"]) {
      const page = await devtools({ open: `${host.base}/docs/rule.html` });
      pages.push(page);
      assert.ok(await page.until(`(() => { try { return ${shown}.notes.card === "The flange"; } catch { return false; } })()`),
                visit);
      assert.deepEqual(await page.evaluate(shown), {
        embed: true, title: "ple120_gearbox.step", notes: { rows: ["Review", "The flange", "The shaft"], chosen: "The flange",
                                                            card: "The flange" },
        library: false, switcher: "PartsAnnotations", open: false, connect: false, extensions: false, close: false,
        own: true, history: 1, isolated: false }, visit);
      assert.equal(await page.evaluate(`${inner}.navigator.serviceWorker.controller !== null`), true, visit);
      // Turning and focusing another item leave the page's history alone.
      await page.evaluate(`${inner}.document.querySelectorAll(".tree.notes .row")[2].click()`);
      assert.ok(await page.until(`${shown}.notes.card === "The shaft"`));
      assert.equal(await page.evaluate("history.length"), 1);
    }

    // A page of another site framing it: refused, by the page itself where its service worker isn't
    // the frame's (the browser keeps another site's frames apart), and nothing starts.
    const theirs = await devtools({ open: `${elsewhere}/elsewhere.html` });
    pages.push(theirs);
    assert.ok(await theirs.until(`location.href === "${elsewhere}/elsewhere.html" && document.readyState === "complete"`));
    await theirs.evaluate(`document.body.innerHTML = '<iframe id="view" src="${host.base}/${link}"></iframe>'`);
    const refused = await devtools({ frame: `${host.base}/${link}` });
    try {
      assert.equal(await refused.until(`document.querySelector(".framed")?.textContent ?? null`),
                   "GeometryView runs on a page of its own, not inside another. Open GeometryView");
      assert.equal(await refused.evaluate("window.geometryView === undefined && window.geometryViewExtensions === undefined"), true);
    } finally {
      refused.close();
    }
  } finally {
    for (const page of pages) await leave(page);
    await host.close();
  }
});

test("under the launcher, a page of its own origin embeds the viewer, cross-origin isolated, and the launcher's " +
     "programs keep the viewer they had; framed without embed=1, it is refused", { skip: !enabled }, async () => {
  const page = await devtools();
  const pagesBefore = viewer.bridge.pages.length;
  try {
    const framedAs = (src) => page.evaluate(`new Promise((done) => {
      const frame = document.createElement("iframe");
      frame.src = ${JSON.stringify(src)};
      frame.onload = () => setTimeout(() => {
        let seen = null;
        try {
          const w = frame.contentWindow;
          seen = { embed: w.document.body?.classList.contains("embed") ?? false, isolated: w.crossOriginIsolated,
                   note: w.document.querySelector("section.card.status:not([hidden]) p")?.textContent ?? null };
        } catch {
          seen = null;
        }
        frame.remove();
        done(seen);
      }, 1500);
      document.body.append(frame);
    })`);
    // Its own token in the address too: embedded, the page never connects to the launcher.
    assert.deepEqual(await framedAs(`/?embed=1&token=${viewer.token}`),
                     { embed: true, isolated: true, note: "The link to this view names no model." });
    assert.equal(viewer.bridge.pages.length, pagesBefore);
    assert.equal(await framedAs("/?plain=1"), null, "refused before the page loaded in it");
  } finally {
    page.close();
  }
});

test("a link to an extension opens the Extensions page on its entry; the hosted site's gallery shows the " +
     "catalogue as text, each extension linked so", { skip: !enabled }, async () => {
  // The gallery as the hosted site has it (Launcher/scripts/site.mjs): Web/catalogue at /extensions/,
  // beside the viewer's api/, reading a catalogue whose text would be markup if it were taken as such.
  const repository = new URL("../../", import.meta.url);
  const mounts = [["/extensions/", fileURLToPath(new URL("Web/catalogue/", repository))],
                  ["/api/", fileURLToPath(new URL("Web/viewer/api/", repository))],
                  ["/fonts/", fileURLToPath(new URL("Launcher/web/fonts/", repository))]];
  const types = { ".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".ttf": "font/ttf" };
  const entry = (id, name, more = {}) => ({ id, name, publisher: "Someone", description: "Draws.", keywords: [],
    versions: [{ version: "1.0.0", engines: { geometryview: ">=0.12.0" }, permissions: { network: [] },
                 packages: { any: { url: "https://example.com/p.zip", size: 10, sha256: "a".repeat(64) } } }], ...more });
  const listed = JSON.stringify({ schema: "geometryview.catalogue/1", name: "GeometryView", extensions: [
    entry("com.example.hostile", '<img src=x onerror="window.__owned = 1">Hostile',
          { description: "<b>Bold</b> claims", keywords: ["<i>k</i>"], homepage: "javascript:window.__owned = 2" }),
    entry("com.example.calm", "Calm", { publisher: "GeometryView", keywords: ["style"], homepage: "https://example.com/calm" })] });
  const server = createServer((request, response) => {
    const path = new URL(request.url, "http://x").pathname;
    if (path === "/catalogue.json") return response.writeHead(200, { "content-type": "application/json" }).end(listed);
    const mount = mounts.find(([prefix]) => path.startsWith(prefix));
    const file = mount && join(mount[1], path.slice(mount[0].length) || "index.html");
    if (!file || !existsSync(file)) return response.writeHead(404).end();
    response.writeHead(200, { "content-type": types[file.slice(file.lastIndexOf("."))] ?? "application/octet-stream" })
      .end(readFileSync(file));
  });
  await new Promise((done) => server.listen(0, "127.0.0.1", done));
  const base = `http://127.0.0.1:${server.address().port}`;
  const gallery = await devtools({ open: `${base}/extensions/` });
  const page = await devtools({ open: `${viewer.address}/` });
  try {
    await gallery.until(`document.querySelector(".status")`);
    await gallery.evaluate(`localStorage.setItem("geometryview.extensions.defaultCatalogue", "${base}/catalogue.json");
                            location.reload(); true`);
    await new Promise((done) => setTimeout(done, 300));
    assert.ok(await gallery.until(`document.querySelectorAll(".card").length === 2`),
              await gallery.evaluate(`document.querySelector(".status")?.textContent`));
    // Its text is text: nothing in it ran, nothing became markup, and a homepage that isn't https isn't a link.
    assert.deepEqual(await gallery.evaluate(`[...document.querySelectorAll(".card h2")].map((h) => h.textContent)`),
                     ['<img src=x onerror="window.__owned = 1">Hostile', "Calm"]);
    assert.equal(await gallery.evaluate(`window.__owned === undefined && !document.querySelector(".card img, .card b, .card i")`), true);
    assert.deepEqual(await gallery.evaluate(`[...document.querySelectorAll(".card")].map((c) =>
      [...c.querySelectorAll("a")].map((a) => a.getAttribute("href")))`),
                     [["../?extension=com.example.hostile"], ["../?extension=com.example.calm", "https://example.com/calm"]]);
    // Another publisher's is listed by GeometryView, its code not reviewed; GeometryView's own is not marked.
    assert.deepEqual(await gallery.evaluate(`[...document.querySelectorAll(".card")].map((c) =>
      [c.querySelector(".publisher").textContent, c.querySelector(".listed")?.textContent ?? null])`),
                     [["by Someone · com.example.hostile", "Listed by GeometryView: its files are checked, its code isn't reviewed."],
                      ["by GeometryView · com.example.calm", null]]);
    // Searched as the Extensions page searches.
    await gallery.evaluate(`const f = document.querySelector(".search"); f.value = "style"; f.dispatchEvent(new Event("input")); true`);
    assert.ok(await gallery.until(`document.querySelectorAll(".card").length === 1`));
    assert.equal(await gallery.evaluate(`document.querySelector(".status").textContent`), "1 of 2 match “style”.");

    // The link: the viewer's Extensions page, on the entry, and no install sheet until the person asks.
    assert.ok(await page.until(`window.geometryViewExtensions !== undefined`));
    await page.evaluate(`localStorage.setItem("geometryview.extensions.defaultCatalogue", ${JSON.stringify(catalogues.default)});
                         location.href = "/?extension=com.aalok.geometryview.styles"; true`);
    await new Promise((done) => setTimeout(done, 300));
    assert.ok(await page.until(`document.querySelector(".extensions-page .entry h3")?.textContent === "Two styles"`),
              await page.evaluate(`document.querySelector(".extensions-page")?.innerText ?? "no page"`));
    assert.equal(await page.evaluate(`!document.querySelector(".sheet.extensions").hidden && !document.querySelector(".install-sheet")`), true);
  } finally {
    await page.evaluate(`localStorage.removeItem("geometryview.extensions.defaultCatalogue"); true`).catch(() => {});
    await gallery.evaluate(`localStorage.removeItem("geometryview.extensions.defaultCatalogue"); true`).catch(() => {});
    page.close();
    gallery.close();
    await new Promise((done) => server.close(done));
  }
});

test("without a launcher, the Mac app's own store says a program needs the launcher, and how to run one",
     { skip: !enabled }, async () => {
  const page = await devtools({ open: `${viewer.address}/` });
  try {
    assert.ok(await page.until(`window.geometryViewExtensions !== undefined`));
    await page.evaluate(`localStorage.setItem("geometryview.extensions.defaultCatalogue", ${JSON.stringify(catalogues.default)}); true`);
    const said = (surface) => page.evaluate(`(async () => {
      const store = await import("./extensions-store.js");
      const backend = await store.pageBackend({ surface: ${JSON.stringify(surface)} });
      const { results } = await backend.call("extensions.search", { query: "" });
      const said = { why: results.find((r) => r.id === "com.example.native").why };
      said.program = await backend.call("extensions.prepare", { id: "com.example.lint" }).catch((e) => e.message);
      said.native = await backend.call("extensions.prepare", { id: "com.example.native" }).catch((e) => e.message);
      const both = await backend.call("extensions.prepare", { id: "com.example.both" });
      await backend.call("extensions.cancel", { ticket: both.ticket });
      said.both = (await import("./api/install.js")).sheetLines(both);
      return said;
    })()`);
    const launcher = "Start one with npx geometryview, or keep one running with geometryview service on.";
    const mac = await said("mac");
    assert.equal(mac.why, `No version of it runs here without GeometryView's launcher. ${launcher}`);
    assert.equal(mac.native, `No version of Native runs here without GeometryView's launcher. ${launcher}`);
    assert.equal(mac.program, `Lint runs a program, which needs GeometryView's launcher. ${launcher}`);
    assert.ok(mac.both.includes("Its program runs only where GeometryView's launcher keeps the package: start one " +
                                "with npx geometryview, or keep one running with geometryview service on, then " +
                                "install it again"), mac.both.join("\n"));
    const browser = await said("browser");
    assert.match(browser.why, /runs in a browser: it needs GeometryView's launcher on a computer/);
    assert.ok(browser.both.includes("Its program runs only where GeometryView's launcher keeps the package, on a " +
                                    "computer: not in a browser"), browser.both.join("\n"));
  } finally {
    await page.evaluate(`localStorage.removeItem("geometryview.extensions.defaultCatalogue"); true`).catch(() => {});
    page.close();
  }
});

test("without a launcher, the page keeps packages itself: installed from a catalogue, run, there again after a " +
     "reload, uninstalled", { skip: !enabled }, async () => {
  const page = await devtools({ open: `${viewer.address}/` });
  const simulation = "com.aalok.geometryview.simulation";
  try {
    assert.ok(await page.until(`window.geometryViewExtensions !== undefined`));
    await page.evaluate(`localStorage.setItem("geometryview.extensions.defaultCatalogue", ${JSON.stringify(catalogues.default)}); true`);
    await page.evaluate(extensionsUi);
    await page.evaluate("__ext.open()");
    await page.until(`__ext.sheet() && !__ext.sheet().hidden`);
    for (const [words, name] of [["simulation", "Simulation viewer"], ["styles", "Two styles"]]) {
      await page.evaluate(`__ext.tab("Find"); __ext.search(${JSON.stringify(words)})`);
      await page.until(`__ext.rows()[0]?.name === ${JSON.stringify(name)}`);
      await page.evaluate(`__ext.openRow(${JSON.stringify(name)})`);
      await page.until(`document.querySelector(".extensions-page .entry")`);
      await page.evaluate(`__ext.press("Install…")`);
      const sheet = await page.until(`__ext.sheetText()`);
      // Not GeometryView's own here: the page's default is a catalogue for developing one.
      const { version } = exampleManifest(words);
      assert.ok(sheet.startsWith(`Install ${name} ${version}?`), sheet);
      await page.evaluate(`document.querySelector(".install-sheet .confirm").click()`);
      assert.ok(await page.until(`__ext.status() === "${name} ${version} is installed."`), await page.evaluate("__ext.status()"));
    }
    const runs = `geometryViewExtensions.list().some((e) => e.id === "${simulation}" && e.packaged)`;
    assert.ok(await page.until(runs), JSON.stringify(await page.evaluate("geometryViewExtensions.list()")));
    assert.deepEqual(await page.until(`__ext.lookStyles().length === 2 && __ext.lookStyles()`), ["Sepia print", "Night studio"]);

    // Again after a reload: kept in this browser, and run as the page starts.
    await page.evaluate("location.reload(); true");
    await new Promise((done) => setTimeout(done, 500));
    assert.ok(await page.until(`window.geometryViewExtensions !== undefined && ${runs}`));
    await page.evaluate(extensionsUi);
    assert.deepEqual(await page.until(`__ext.lookStyles().length === 2 && __ext.lookStyles()`), ["Sepia print", "Night studio"]);

    // Uninstalled: it stops.
    await page.evaluate("__ext.open()");
    await page.until(`__ext.rows().length === 2`);
    await page.evaluate(`__ext.openRow("Simulation viewer")`);
    await page.until(`document.querySelector(".extensions-page .entry")`);
    await page.evaluate(`__ext.press("Uninstall")`);
    assert.ok(await page.until(`!geometryViewExtensions.list().some((e) => e.id === "${simulation}")`));
  } finally {
    await page.evaluate(`localStorage.removeItem("geometryview.extensions.defaultCatalogue");
                         localStorage.removeItem("geometryview.extensions.installed");
                         new Promise((done) => { const r = indexedDB.deleteDatabase("geometryview-extensions");
                                                 r.onsuccess = r.onerror = r.onblocked = () => done(true); })`).catch(() => {});
    page.close();
  }
});

test("a launcher that starts again shows nothing the last one's programs showed, as its own sessions or another's",
     { skip: !enabled }, async () => {
  const program = await connect({ port: viewer.port, token: viewer.clientToken, protocols: [2, 1], client: { name: "before" } });
  const { min, max } = await program.request("open", { path: model });
  const plain = (await program.request("picture")).png;
  await program.request("layers.set", { schema: "geometryview.annotations/1", id: "findings", title: "Findings", items: [] });
  // And a section of its own, cutting the model through its middle.
  const middle = min.map((v, k) => (v + max[k]) / 2);
  await program.request("section", { planes: [{ point: middle, normal: [0, 0, 1] }] });
  let cut = plain;
  for (const end = Date.now() + 5000; Date.now() < end && cut === plain;) {
    await new Promise((done) => setTimeout(done, 50));
    cut = (await program.request("picture")).png;
  }
  assert.notEqual(cut, plain, "the program's section cuts the model");
  const programLayers = async () => (await viewer.bridge.request("annotations.list")).layers.map((l) => l.id)
    .filter((id) => /^c\d+:/.test(id));
  assert.equal((await programLayers()).length, 1);
  // The launcher goes, and another starts in its place: the page joins it again, and keeps none of
  // the last one's sessions' layers, which nothing could clear, and its first session's c1 would
  // take for its own.
  const { port } = viewer;
  program.close();
  await viewer.close();
  viewer = await startViewer({ port, home: launcherHome, runFile: true, defaultCatalogue: catalogues.default });
  await viewer.bridge.page(30_000);
  assert.deepEqual(await programLayers(), []);
  // Nor its section: the model is whole again.
  const after = await connect({ port: viewer.port, token: viewer.clientToken, protocols: [2, 1], client: { name: "after" } });
  try {
    let now = cut;
    for (const end = Date.now() + 5000; Date.now() < end && now !== plain;) {
      await new Promise((done) => setTimeout(done, 50));
      now = (await after.request("picture")).png;
    }
    assert.equal(now, plain, "the last launcher's program's section is gone");
  } finally {
    after.close();
  }
});
