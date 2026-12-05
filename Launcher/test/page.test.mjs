// The whole chain the AI tools use where there is no native engine: the launcher's server, the
// viewer's page in a browser, and the bridge between them, opening a model and drawing a picture.
// It needs Chrome and WebGPU, so it runs only with GEOMETRYVIEW_E2E=1. GEOMETRYVIEW_CHROME names
// another browser and GEOMETRYVIEW_CHROME_FLAGS adds flags, as on Linux without a GPU;
// GEOMETRYVIEW_E2E_PICTURE saves the picture drawn.

import { spawn } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { stat } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { fileURLToPath } from "node:url";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { startViewer } from "../src/web.mjs";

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

let viewer, chrome, profile;

before(async () => {
  if (!enabled) return;
  viewer = await startViewer();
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
  if (profile) rmSync(profile, { recursive: true, force: true });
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

  await assert.rejects(viewer.bridge.request("render", { isolate: ["no such part"] }),
                       /No part's name contains/);
});

// The page itself, over the DevTools protocol, for what only a person does: clicks and keys.
async function devtools() {
  let port;
  for (let i = 0; i < 50 && !port; ++i) {
    try {
      port = readFileSync(join(profile, "DevToolsActivePort"), "utf8").split("\n")[0];
    } catch {
      await new Promise((done) => setTimeout(done, 100));
    }
  }
  const targets = await fetch(`http://127.0.0.1:${port}/json/list`).then((r) => r.json());
  const target = targets.find((t) => t.type === "page" && t.url.startsWith(viewer.url.split("/?")[0]));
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
  return { evaluate, until, key, close: () => socket.close() };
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
