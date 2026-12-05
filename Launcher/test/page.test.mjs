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
                              "--window-size=1400,900", ...chromeFlags, viewer.url], { stdio: "ignore" });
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
