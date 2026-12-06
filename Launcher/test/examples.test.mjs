// The example programs in client/examples, run as a person runs them, against a launcher and a page
// as the bridge sees one: what they declare, what they show, and, for review pins, the layer they
// keep beside the model.

import { spawn } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { startViewer } from "../src/web.mjs";
import { layerPath, loadLayer, noted, pinItem } from "../client/examples/review-pins.mjs";
import { measured, measureItem, mm } from "../client/examples/measure.mjs";

const home = mkdtempSync(join(tmpdir(), "geometryview-examples-"));
const model = join(home, "bracket.stl");
writeFileSync(model, "solid s\nendsolid s\n");
let viewer;

before(async () => {
  viewer = await startViewer({ home, runFile: true });
});

after(async () => {
  await viewer.close();
});

const until = async (check, ms = 4000) => {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (check()) return true;
    await new Promise((done) => setTimeout(done, 10));
  }
  return check();
};

// GeometryView's own keys, as programs name them, read from the page's key map (Web/viewer/input.js,
// the Mac's defaults too): a program's command never gets one.
const ownKeys = (() => {
  const source = readFileSync(new URL("../../Web/viewer/input.js", import.meta.url), "utf8");
  const table = source.slice(source.indexOf("const kKeys = {"), source.indexOf("};", source.indexOf("const kKeys = {")));
  return new Set([...table.matchAll(/(?:^|[\s{,])"?([A-Za-z0-9]+)"?:\s*\{/g)].map(([, key]) => key)
    .filter((key) => /^[a-z0-9]$/i.test(key)).map((key) => (/[A-Z]/.test(key) ? `shift+${key.toLowerCase()}` : key)));
})();

test("the page's own keys are read as the viewer reads them", () => {
  for (const key of ["f", "p", "s", "t", "w", "i", "1", "shift+h"]) assert.ok(ownKeys.has(key), key);
  assert.ok(!ownKeys.has("n") && !ownKeys.has("m"));
});

// A page that answers as the viewer does: a model described, layers reported, keys granted unless
// GeometryView has them.
function fakePage() {
  const asked = [];
  const files = [{ name: "bracket.stl", bytes: 19, hash: "65369636f14400dafba2d821369ac78e" }];
  const handlers = {
    open: () => ({ names: ["bracket.stl"], files }),
    "api.describe": () => ({ names: ["bracket.stl"], files }),
    annotations: ({ text }) => {
      const layer = JSON.parse(text);
      return { layer: layer.id, items: layer.items.length, targets: { ok: layer.items.length } };
    },
    programs: ({ programs }) => ({
      programs: programs.map((p) => ({ client: p.client, problems: [],
                                       commands: p.commands.map((c) => (ownKeys.has(c.key)
                                         ? { id: c.id, refused: "GeometryView uses this key" } : { id: c.id, key: c.key })) })),
    }),
  };
  const connection = {
    send(text) {
      const { id, method, params } = JSON.parse(text);
      asked.push({ method, params });
      setImmediate(async () => {
        const handler = handlers[method] ?? (() => ({}));
        connection.onmessage(JSON.stringify({ id, result: await handler(params) }));
      });
    },
    close() {},
  };
  const programs = () => asked.filter((a) => a.method === "programs").at(-1)?.params.programs ?? [];
  return {
    connection,
    asked,
    emit: (event, params) => connection.onmessage(JSON.stringify({ event, params })),
    program: (name) => programs().find((p) => p.name === name),
    layer: () => {
      const shown = asked.filter((a) => a.method === "annotations").at(-1);
      return shown && JSON.parse(shown.params.text);
    },
    detach: () => connection.onclose(),
  };
}

function run(example, ...args) {
  const child = spawn(process.execPath, [new URL(`../client/examples/${example}`, import.meta.url).pathname, ...args],
                      { env: { ...process.env, GEOMETRYVIEW_HOME: home }, stdio: ["pipe", "pipe", "pipe"] });
  child.output = "";
  child.stdout.on("data", (chunk) => { child.output += chunk; });
  child.stderr.on("data", (chunk) => { child.output += chunk; });
  return child;
}

test("review pins: a pin where the person clicks, in the tone chosen, kept beside the model", async () => {
  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const child = run("review-pins.mjs", model);
  try {
    assert.ok(await until(() => page.program("review-pins")?.panels.length === 1), child.output);
    const me = page.program("review-pins");
    assert.deepEqual(me.commands.map((c) => [c.id, c.key]), [["pin", "n"], ["undo", "shift+n"]]);
    assert.deepEqual(me.panels[0].rows.map((r) => r.kind), ["value", "value", "choice", "toggle", "button"]);
    assert.ok(await until(() => child.output.includes("Press N")), child.output);
    assert.doesNotMatch(child.output, /has no key/);

    // A click before P drops nothing; after it, one pin, in the tone chosen.
    const pick = { document: 0, node: 3, name: "Bracket", path: ["#12", "#40"], face: 2, point: [1.23456, 2, 3] };
    page.emit("pick", pick);
    page.emit("command", { client: me.client, command: "tone", panel: "pins", value: "critical" });
    page.emit("command", { client: me.client, command: "pin" });
    assert.ok(await until(() => page.program("review-pins").panels[0].rows.find((r) => r.id === "armed")?.on === true));
    assert.equal(existsSync(layerPath(model)), false);
    page.emit("pick", pick);
    assert.ok(await until(() => existsSync(layerPath(model))), child.output);
    const kept = JSON.parse(readFileSync(layerPath(model), "utf8"));
    assert.deepEqual(kept.model, { name: "bracket.stl", bytes: 19, hash: "65369636f14400dafba2d821369ac78e" });
    assert.deepEqual(kept.items, [{
      id: "pin-1", title: "Pin 1: Bracket", label: "1", tone: "critical",
      emphasis: [{ target: { occurrence: ["#12", "#40"] }, tone: "critical" }],
      shapes: [{ kind: "point", at: [1.235, 2, 3] }],
    }]);
    // The file is kept, then the layer sent: the page has it a moment after.
    assert.ok(await until(() => page.layer()?.items.length === 1), "shown as kept");

    // A note typed in the terminal goes to the newest pin; a click on the pin focuses it.
    child.stdin.write("Check the fillet radius\n");
    assert.ok(await until(() => JSON.parse(readFileSync(layerPath(model), "utf8")).items[0].body === "Check the fillet radius"));
    assert.ok(await until(() => page.layer().items[0].label === "1 Check the fillet radius"), page.layer().items[0].label);
    page.emit("pick", { layer: page.layer().id, item: "pin-1" });
    assert.ok(await until(() => page.asked.some((a) => a.method === "focus" && a.params.item === "pin-1")));

    // Taken away again; the file stays, empty.
    page.emit("command", { client: me.client, command: "undo", panel: "pins" });
    assert.ok(await until(() => JSON.parse(readFileSync(layerPath(model), "utf8")).items.length === 0));
  } finally {
    child.kill();
    page.detach();
  }
});

test("review pins: the layer kept is read again, and pins are numbered on from it", () => {
  writeFileSync(layerPath(model), JSON.stringify({ schema: "geometryview.annotations/1", id: "review", title: "Review pins",
                                                   items: [{ id: "pin-4", title: "Pin 4: Cover" }] }));
  const layer = loadLayer(model);
  assert.equal(layer.items.length, 1);
  const item = pinItem(layer, { name: "Shaft", path: ["#9"], point: [0, 0, 0] }, "note");
  assert.equal(item.id, "pin-5");
  assert.equal(noted(item, "x".repeat(40)).label, `5 ${"x".repeat(27)}…`);
});

test("measure: two clicks make a dimension and its parts along each axis", async () => {
  assert.deepEqual(measured([0, 0, 0], [3, -4, 0]), { distance: 5, along: [3, -4, 0] });
  assert.equal(mm(-0.001), "0.00 mm");
  assert.equal(measureItem(1, [0, 0, 0], [3, 4, 12]).shapes[0].text, "13.00 mm");

  const page = fakePage();
  viewer.bridge.attach(page.connection);
  const child = run("measure.mjs");
  try {
    assert.ok(await until(() => page.program("measure")?.panels.length === 1), child.output);
    const me = page.program("measure");
    assert.deepEqual(me.commands.map((c) => [c.id, c.key]), [["measure", "m"]]);
    assert.ok(await until(() => child.output.includes("Press M")), child.output);

    page.emit("command", { client: me.client, command: "measure" });
    assert.ok(await until(() => page.program("measure").panels[0].rows[0].text === "Click the first end."));
    page.emit("pick", { name: "Plate", path: ["#5"], point: [10, 0, 0] });
    assert.ok(await until(() => page.layer()?.items.some((item) => item.id === "end")), "the first end shown");
    page.emit("pick", { name: "Plate", path: ["#5"], point: [13, 4, 0] });
    assert.ok(await until(() => page.layer()?.items.length === 1 && page.layer().items[0].id === "m1"));
    const [item] = page.layer().items;
    assert.deepEqual(item.shapes[0], { kind: "dimension", from: [10, 0, 0], to: [13, 4, 0], text: "5.00 mm", role: "measure" });
    const values = Object.fromEntries(page.program("measure").panels[0].rows.filter((r) => r.kind === "value")
      .map((r) => [r.key, r.value]));
    assert.deepEqual(values, { Distance: "5.00 mm", "Along x": "3.00 mm", "Along y": "4.00 mm", "Along z": "0.00 mm" });
    assert.match(child.output, /Distance 1: 5\.00 mm/);

    // A click while not measuring draws nothing; Clear takes the measurements away.
    page.emit("pick", { name: "Plate", path: ["#5"], point: [0, 0, 0] });
    page.emit("command", { client: me.client, command: "clear", panel: "measure" });
    assert.ok(await until(() => page.layer()?.items.length === 0));
  } finally {
    child.kill();
    page.detach();
  }
});
