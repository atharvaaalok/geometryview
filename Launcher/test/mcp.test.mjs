// Drives the tool server as an AI app does: start it, initialise, list tools and call them.

import { spawn } from "node:child_process";
import { existsSync, mkdtempSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { after, before, test } from "node:test";
import assert from "node:assert/strict";

// The models are in the repository's test-models folder, which git ignores (see test-models/README.md
// there), or under GEOMETRYVIEW_FIXTURES. A test whose model is missing is skipped.
const fixtures = process.env.GEOMETRYVIEW_FIXTURES ??
                 fileURLToPath(new URL("../../test-models/", import.meta.url));
const model = join(fixtures, "models/u8ii_kv100_motor.step");
const folder = join(fixtures, "models");

let server;
let nextId = 1;
const pending = new Map();

function call(method, params) {
  const id = nextId++;
  server.stdin.write(JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n");
  return new Promise((resolve) => pending.set(id, resolve));
}

before(() => {
  server = spawn(process.execPath, [fileURLToPath(new URL("../bin/geometryview.mjs", import.meta.url)),
                                    "--mcp"], {
    stdio: ["pipe", "pipe", "inherit"],
    // Never the person's own ~/.geometryview.
    env: { ...process.env, GEOMETRYVIEW_HOME: mkdtempSync(join(tmpdir(), "geometryview-home-")) },
  });
  let buffered = "";
  server.stdout.on("data", (chunk) => {
    buffered += chunk;
    let newline;
    while ((newline = buffered.indexOf("\n")) >= 0) {
      const message = JSON.parse(buffered.slice(0, newline));
      buffered = buffered.slice(newline + 1);
      pending.get(message.id)?.(message);
      pending.delete(message.id);
    }
  });
});

after(() => server.kill());

test("it introduces itself in the client's protocol version", async () => {
  const { result } = await call("initialize", {
    protocolVersion: "2025-06-18",
    capabilities: {},
    clientInfo: { name: "test", version: "1" },
  });
  assert.equal(result.protocolVersion, "2025-06-18");
  assert.ok(result.capabilities.tools);
  assert.match(result.instructions, /open_model/);
  assert.match(result.instructions, /cited as/);
  server.stdin.write(JSON.stringify({ jsonrpc: "2.0", method: "notifications/initialized" }) + "\n");
});

test("it lists its ten tools with schemas", async () => {
  const { result } = await call("tools/list", {});
  assert.deepEqual(result.tools.map((tool) => tool.name).sort(),
                   ["get_structure", "install_extension", "list_programs", "open_in_viewer", "open_model", "render_view",
                    "run_command", "search_extensions", "start_program", "view_folder"]);
  for (const tool of result.tools) {
    assert.equal(tool.inputSchema.type, "object");
  }
});

test("render_view offers every drawing style, studio last", async () => {
  const { result } = await call("tools/list", {});
  const render = result.tools.find((tool) => tool.name === "render_view");
  assert.deepEqual(render.inputSchema.properties.style.enum,
                   ["illustration", "metal", "clay", "blueprint", "technical", "studio"]);
});

test("render_view and open_in_viewer can show the triangles", async () => {
  const { result } = await call("tools/list", {});
  for (const name of ["render_view", "open_in_viewer"]) {
    const tool = result.tools.find((t) => t.name === name);
    assert.equal(tool.inputSchema.properties.triangles.type, "boolean", name);
    assert.match(tool.description, /triangles/, name);
  }
});

test("a missing file is a tool error the model can read", async () => {
  const { result } = await call("tools/call", {
    name: "open_model",
    arguments: { path: "/nowhere/part.step" },
  });
  assert.equal(result.isError, true);
  assert.match(result.content[0].text, /no file/);
});

test("it opens a model, lists its parts and pictures one alone", { skip: !existsSync(model) },
     async () => {
  const opened = await call("tools/call", { name: "open_model", arguments: { path: model } });
  assert.notEqual(opened.result.isError, true, opened.result.content[0].text);
  assert.match(opened.result.content[0].text, /19 parts/);
  assert.match(opened.result.content[0].text, /stator — assembly, 5 parts/);

  const structure = await call("tools/call", {
    name: "get_structure",
    arguments: { path: model, filter: "magnet" },
  });
  assert.match(structure.result.content[0].text, /magnets — part, 42 bodies/);
  assert.doesNotMatch(structure.result.content[0].text, /housing/);

  // Each part's address: the file's ids from the root, as a layer's target.
  const addressed = await call("tools/call", {
    name: "get_structure",
    arguments: { path: model, filter: "magnet", addresses: true },
  });
  assert.match(addressed.result.content[0].text,
               /magnets — part, 42 bodies — \{"occurrence": \["#\d+", "#\d+"(, "#\d+")*\]\}/);

  const picture = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, isolate: ["rotor"], view: "front", width: 400, height: 300,
                 section: [{ axis: "x", at: 0.5 }] },
  });
  const image = picture.result.content.find((item) => item.type === "image");
  assert.equal(image.mimeType, "image/png");
  assert.equal(Buffer.from(image.data, "base64").subarray(1, 4).toString(), "PNG");

  const studio = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, style: "studio", width: 400, height: 300 },
  });
  assert.notEqual(studio.result.isError, true, studio.result.content[0].text);
  assert.match(studio.result.content.find((item) => item.type === "text").text, /studio/);

  // The same picture with each triangle's sides drawn differs, and says so.
  const plain = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, isolate: ["rotor"], width: 400, height: 300 },
  });
  const lined = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, isolate: ["rotor"], width: 400, height: 300, triangles: true },
  });
  assert.notEqual(lined.result.isError, true, lined.result.content[0].text);
  assert.match(lined.result.content.find((item) => item.type === "text").text, /with its triangles/);
  const pictureOf = (answer) => answer.result.content.find((item) => item.type === "image").data;
  assert.notEqual(pictureOf(lined), pictureOf(plain));

  const nothing = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, isolate: ["no such part"] },
  });
  assert.equal(nothing.result.isError, true);
  assert.match(nothing.result.content[0].text, /No part's name contains/);

  // A layer toning the magnets by their address, focused over the rest as glass: the answer says
  // how its target resolved.
  const address = JSON.parse(addressed.result.content[0].text.match(/magnets — part, 42 bodies — (\{.*\})/)[1]);
  const layer = { schema: "geometryview.annotations/1", id: "check", title: "Check",
                  items: [{ id: "magnets", title: "Magnets",
                            emphasis: [{ target: address, tone: "caution" }] }] };
  const focused = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, width: 400, height: 300, annotations: layer, focus: "magnets",
                 context: "glass" },
  });
  assert.notEqual(focused.result.isError, true, focused.result.content[0].text);
  const said = focused.result.content.find((item) => item.type === "text").text;
  assert.match(said, /focused on magnets \(the rest glass\)/);
  assert.match(said, /"targets":\{"ok":1,"missing":0/);
  assert.notEqual(pictureOf(focused), pictureOf(plain));

  // Cut by a plane at any angle: not the picture uncut.
  const cut = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, isolate: ["rotor"], width: 400, height: 300,
                 planes: [{ point: [0, 0, 0], normal: [1, 1, 0] }] },
  });
  assert.notEqual(cut.result.isError, true, cut.result.content[0].text);
  assert.notEqual(pictureOf(cut), pictureOf(plain));

  // A focus needs its layer, and an item the layer has.
  const lone = await call("tools/call", {
    name: "render_view", arguments: { path: model, focus: "magnets" },
  });
  assert.equal(lone.result.isError, true);
  assert.match(lone.result.content[0].text, /pass the layer too/);
  const unknown = await call("tools/call", {
    name: "render_view", arguments: { path: model, annotations: layer, focus: "nothing" },
  });
  assert.equal(unknown.result.isError, true);
  assert.match(unknown.result.content[0].text, /no item nothing/);

  // At one of the places the item gives: framed there, not as a whole; one it hasn't, refused.
  const placed = { ...layer, items: [{ ...layer.items[0],
    places: [{ title: "Near the middle", frame: { min: [-5, -5, -5], max: [5, 5, 5] } }] }] };
  const atPlace = await call("tools/call", {
    name: "render_view",
    arguments: { path: model, width: 400, height: 300, annotations: placed, focus: "magnets",
                 context: "glass", place: 1 },
  });
  assert.notEqual(atPlace.result.isError, true, atPlace.result.content[0].text);
  assert.match(atPlace.result.content.find((item) => item.type === "text").text,
               /focused on magnets, place 1 \(the rest glass\)/);
  assert.notEqual(pictureOf(atPlace), pictureOf(focused));
  const noPlace = await call("tools/call", {
    name: "render_view", arguments: { path: model, annotations: placed, focus: "magnets", place: 2 },
  });
  assert.equal(noPlace.result.isError, true);
  assert.match(noPlace.result.content[0].text, /has no place 2/);
  const placeAlone = await call("tools/call", {
    name: "render_view", arguments: { path: model, annotations: placed, place: 1 },
  });
  assert.equal(placeAlone.result.isError, true);
  assert.match(placeAlone.result.content[0].text, /pass focus too/);
});

test("it pictures a folder on one sheet, with a numbered index", { skip: !existsSync(model) }, async () => {
  const sheet = await call("tools/call", {
    name: "view_folder",
    arguments: { path: folder, filter: "motor", sort: "size", cell: 128 },
  });
  assert.notEqual(sheet.result.isError, true, sheet.result.content.at(-1).text);
  const image = sheet.result.content.find((item) => item.type === "image");
  assert.equal(Buffer.from(image.data, "base64").subarray(1, 4).toString(), "PNG");
  const text = sheet.result.content.find((item) => item.type === "text").text;
  assert.match(text, /^1 of \d+ STEP and STL files .* matching "motor"/);
  assert.match(text, /1\. u8ii_kv100_motor\.step: 87\.1 × 87\.1 × 29\.1 mm, 19 parts/);

  const none = await call("tools/call", {
    name: "view_folder",
    arguments: { path: folder, filter: "no such file" },
  });
  assert.match(none.result.content[0].text, /No STEP or STL files matching "no such file"/);

  const notFolder = await call("tools/call", { name: "view_folder", arguments: { path: model } });
  assert.equal(notFolder.result.isError, true);
  assert.match(notFolder.result.content[0].text, /is not a folder/);
});
