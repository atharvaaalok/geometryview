// The layers beside a model in a connected folder, as the web viewer follows them: its own and
// others under its name, each a layer of its own, shown again as they change and taken away once
// gone (Web/viewer/beside-layers.js).

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { BesideLayers, isBeside, uniqueId } from "../../Web/viewer/beside-layers.js";

// The cases the Mac app's AnnotationLayers.swift runs too (--beside-check).
const shared = JSON.parse(readFileSync(new URL("../../Tests/data/beside-layers.json", import.meta.url), "utf8"));

// A connected folder in memory: paths to { text, lastModified }.
function fakeFolders(files) {
  const read = [];
  return {
    files,
    read,
    async list(root, dir) {
      const prefix = dir ? `${dir}/` : "";
      return Object.keys(files).filter((p) => p.startsWith(prefix) && !p.slice(prefix.length).includes("/"))
        .map((p) => ({ name: p.slice(prefix.length), kind: "file" }));
    },
    async file(root, path) {
      const f = files[path];
      if (!f) throw new Error("gone");
      read.push(path);
      return { name: path.split("/").pop(), size: f.text.length, lastModified: f.lastModified, text: async () => f.text };
    },
  };
}

const layer = (id, title = id) => JSON.stringify({ schema: "geometryview.annotations/1", id, title, items: [] });

function engine() {
  const shown = new Map();
  const log = [];
  return {
    shown,
    log,
    show(text) {
      let document;
      try {
        document = JSON.parse(text);
      } catch {
        log.push("refused"); // as the engine: what was shown stays
        return;
      }
      shown.set(document.id, document);
      log.push(`show ${document.id}`);
    },
    clear(id) {
      shown.delete(id);
      log.push(`clear ${id}`);
    },
  };
}

test("a layer beside a model is its own or one under its name, as the Mac finds them", () => {
  for (const { name, stem, models, is } of shared.beside) {
    assert.equal(isBeside(name, stem, models), is, `${name} beside ${stem} among ${models}`);
  }
});

test("a model with a dotted name keeps its own layer: it doesn't show on the model whose name starts its", async () => {
  const folders = fakeFolders({
    "motor.step": { text: "", lastModified: 1 },
    "motor.v2.step": { text: "", lastModified: 1 },
    "motor.annotations.json": { text: layer("motor"), lastModified: 1 },
    "motor.v2.annotations.json": { text: layer("v2"), lastModified: 1 },
    "motor.lint.annotations.json": { text: layer("lint"), lastModified: 1 },
  });
  const e = engine();
  const layers = new BesideLayers({ folders, show: e.show, clear: e.clear, every: 1e9 });
  await layers.follow([{ root: "r", path: "motor.step" }]);
  try {
    assert.deepEqual([...e.shown.keys()].sort(), ["lint", "motor"]);
  } finally {
    layers.reset();
  }
});

test("a layer takes an id no other file shown has, as on the Mac", () => {
  for (const { id, taken, is } of shared.unique) assert.equal(uniqueId(id, new Set(taken)), is);
});

test("the layers beside a model show, each under an id of its own, followed as they change", async () => {
  const folders = fakeFolders({
    "parts/motor.step": { text: "", lastModified: 1 },
    "parts/motor.annotations.json": { text: layer("review"), lastModified: 1 },
    "parts/motor.lint.annotations.json": { text: layer("review", "Lint"), lastModified: 1 },
    "parts/pump.annotations.json": { text: layer("pump"), lastModified: 1 },
    "motor.annotations.json": { text: layer("elsewhere"), lastModified: 1 },
  });
  const e = engine();
  const layers = new BesideLayers({ folders, show: e.show, clear: e.clear, every: 1e9 });
  await layers.follow([{ root: "r", path: "parts/motor.step" }]);
  try {
    // Both files show; the second's id, which the first has, takes -2.
    assert.deepEqual([...e.shown.keys()].sort(), ["review", "review-2"]);
    assert.equal(e.shown.get("review-2").title, "Lint");
    assert.deepEqual(layers.shown, new Map([["motor.annotations.json", "review"], ["motor.lint.annotations.json", "review-2"]]));

    // Unchanged, nothing shows again; a file touched but the same isn't shown again either.
    e.log.length = 0;
    await layers.look();
    folders.files["parts/motor.annotations.json"].lastModified = 2;
    await layers.look();
    assert.deepEqual(e.log, []);

    // Changed, it shows again under its id; given a new id, the old layer goes.
    folders.files["parts/motor.lint.annotations.json"] = { text: layer("review", "Lint again"), lastModified: 3 };
    await layers.look();
    assert.equal(e.shown.get("review-2").title, "Lint again");
    folders.files["parts/motor.lint.annotations.json"] = { text: layer("lint"), lastModified: 4 };
    await layers.look();
    assert.deepEqual([...e.shown.keys()].sort(), ["lint", "review"]);

    // A file that can't be read keeps the layer it had: the engine says what is wrong with it.
    folders.files["parts/motor.lint.annotations.json"] = { text: "{ half", lastModified: 5 };
    e.log.length = 0;
    await layers.look();
    assert.deepEqual(e.log, ["refused"]);
    assert.ok(e.shown.has("lint"));

    // A new one appears; one gone is taken away.
    folders.files["parts/motor.measure.annotations.json"] = { text: layer("measure"), lastModified: 1 };
    delete folders.files["parts/motor.annotations.json"];
    await layers.look();
    assert.deepEqual([...e.shown.keys()].sort(), ["lint", "measure"]);

    // A layer dropped with an id one beside has takes another.
    await layers.showFile({ name: "mine.json", size: 10, lastModified: 1, text: async () => layer("measure", "Mine") });
    assert.equal(e.shown.get("measure-2").title, "Mine");
  } finally {
    layers.reset();
  }
  // Closed, nothing is looked at: the layers went with the model.
  folders.read.length = 0;
  await layers.look();
  assert.deepEqual(folders.read, []);
  assert.deepEqual(layers.shown, new Map());
});

test("the folder is looked at every so often while a model is open, and not after", async () => {
  const folders = fakeFolders({ "motor.step": { text: "", lastModified: 1 } });
  const e = engine();
  const layers = new BesideLayers({ folders, show: e.show, clear: e.clear, every: 10 });
  await layers.follow([{ root: "r", path: "motor.step" }]);
  folders.files["motor.annotations.json"] = { text: layer("late"), lastModified: 1 };
  for (let i = 0; i < 100 && !e.shown.has("late"); i += 1) await new Promise((done) => setTimeout(done, 10));
  assert.ok(e.shown.has("late"));
  layers.reset();
  const read = folders.read.length;
  await new Promise((done) => setTimeout(done, 50));
  assert.equal(folders.read.length, read);
});

test("a layer file whose id is in a program's form shows as the file's own: no program's layer replaces it", async () => {
  const folders = fakeFolders({
    "motor.step": { text: "", lastModified: 1 },
    "motor.annotations.json": { text: layer("c1:findings"), lastModified: 1 },
  });
  const e = engine();
  const layers = new BesideLayers({ folders, show: e.show, clear: e.clear, every: 1e9 });
  await layers.follow([{ root: "r", path: "motor.step" }]);
  try {
    // Dropped, the same: and the two are each a layer of their own.
    await layers.showFile({ name: "dropped.json", size: 10, lastModified: 1, text: async () => layer("c1:findings") });
    assert.deepEqual([...e.shown.keys()].sort(), ["file-c1:findings", "file-c1:findings-2"]);
    assert.deepEqual([...layers.shown.values()].sort(), ["file-c1:findings", "file-c1:findings-2"]);
  } finally {
    layers.reset();
  }
});

test("a layer file shown gives the id it shows under: one shown again under the same key replaces it, and two of " +
     "the same name under keys of their own, as a link's addresses are, are each a layer of their own", async () => {
  const e = engine();
  const layers = new BesideLayers({ folders: fakeFolders({}), show: e.show, clear: e.clear, every: 1e9 });
  const file = (id, title = id) => ({ name: "review.json", size: 10, lastModified: 1, text: async () => layer(id, title) });
  assert.equal(await layers.showFile(file("review"), "\nhttps://example.com/a/review.json"), "review");
  assert.equal(await layers.showFile(file("review"), "\nhttps://example.com/b/review.json"), "review-2");
  assert.deepEqual([...e.shown.keys()].sort(), ["review", "review-2"]);
  // The first again, changed: it keeps its id, and the other keeps its own.
  assert.equal(await layers.showFile(file("review", "Again"), "\nhttps://example.com/a/review.json"), "review");
  assert.equal(e.shown.get("review").title, "Again");
  assert.deepEqual([...e.shown.keys()].sort(), ["review", "review-2"]);
  // By its name alone, as a dropped file is, it is a third.
  assert.equal(await layers.showFile(file("review")), "review-3");
  // One that can't be read has no id to give.
  assert.equal(await layers.showFile({ name: "bad.json", size: 3, lastModified: 1, text: async () => "{x" }), null);
});
