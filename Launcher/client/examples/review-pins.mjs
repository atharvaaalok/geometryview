#!/usr/bin/env node
// Review pins, kept beside the model: pin a question where it is, and the pins are saved as the
// model's own annotation layer, `<model>.annotations.json`. The GeometryView app shows that file
// with the model from then on, wherever it may read the model's folder; this program loads it again
// next time. Start GeometryView first (`npx geometryview`), then:
//
//   node review-pins.mjs model.step
//
// In the viewer's Programs view: "Pin the next click" (P) drops a pin where you click next, in the
// tone chosen; clicking a pin focuses it; "Take the last pin away" undoes one. Type a line here and
// press Enter to give the newest pin a note. Ctrl-C stops it; the pins stay in the file.

import { existsSync, readFileSync, renameSync, statSync, writeFileSync } from "node:fs";
import { basename, dirname, extname, join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { pathToFileURL } from "node:url";
import { connect } from "../index.mjs";

export const tones = ["caution", "critical", "note"];

/// Where a model's layer is kept: beside it, under its name, as the app looks for it.
export function layerPath(model) {
  return join(dirname(model), `${basename(model, extname(model))}.annotations.json`);
}

/// The pins kept for `model`, or none yet.
export function loadLayer(model) {
  const empty = { schema: "geometryview.annotations/1", id: "review", title: "Review pins", items: [] };
  if (!existsSync(layerPath(model))) return empty;
  const kept = JSON.parse(readFileSync(layerPath(model), "utf8"));
  return { ...empty, ...kept, items: Array.isArray(kept.items) ? kept.items : [] };
}

/// Saves the layer whole: written beside the file, then moved over it, so the app, which follows
/// the file, never reads half of one.
export function saveLayer(model, layer) {
  const path = layerPath(model);
  writeFileSync(`${path}.partial`, `${JSON.stringify(layer, null, 2)}\n`);
  renameSync(`${path}.partial`, path);
}

const round = (value) => Math.round(value * 1000) / 1000;

/// The pin after the layer's last, dropped where `pick` landed on a part: the part toned, a point
/// where the click was, and the pin's number for its label.
export function pinItem(layer, pick, tone) {
  const n = Math.max(0, ...layer.items.map((item) => Number(/^pin-(\d+)$/.exec(item.id)?.[1] ?? 0))) + 1;
  return {
    id: `pin-${n}`,
    title: `Pin ${n}: ${pick.name}`,
    label: String(n),
    tone,
    emphasis: [{ target: { occurrence: pick.path }, tone }],
    shapes: [{ kind: "point", at: pick.point.map(round) }],
  };
}

/// A pin given a note: its body, and the start of it on its label.
export function noted(item, note) {
  const number = item.id.replace("pin-", "");
  const short = note.length > 28 ? `${note.slice(0, 27)}…` : note;
  return { ...item, body: note, label: `${number} ${short}` };
}

function panel(layer, armed, tone, file) {
  return {
    id: "pins",
    title: "Review pins",
    rows: [
      { kind: "value", key: "Pins", value: layer.items.length },
      { kind: "value", key: "Kept in", value: basename(file) },
      { kind: "choice", id: "tone", label: "Tone", options: tones, value: tone },
      { kind: "toggle", id: "armed", label: "Pin the next click", on: armed },
      ...(layer.items.length ? [{ kind: "list", items: layer.items.slice(-8).map((item) => item.title) }] : []),
      { kind: "button", id: "undo", label: "Take the last pin away" },
    ],
  };
}

async function main() {
  const model = process.argv[2] && resolve(process.argv[2]);
  if (!model) {
    console.error("usage: node review-pins.mjs model.step");
    process.exit(2);
  }
  const viewer = await connect({ client: { name: "review-pins", version: "1.0.0" } });
  const layer = loadLayer(model);
  let armed = false;
  let tone = tones[0];

  // The model, and the layer named for it: its hash tells a later version of the file apart.
  const described = await viewer.request("open", { path: model });
  const file = (described.files ?? []).find((f) => f.name === basename(model));
  layer.model = { name: basename(model), bytes: statSync(model).size, ...(file?.hash ? { hash: file.hash } : {}) };
  const report = await viewer.request("layers.set", layer);
  if (layer.items.length) {
    console.log(`${layer.items.length} pins from ${layerPath(model)}, ${report.targets?.ok ?? 0} of their parts found.`);
  }

  const show = () => viewer.request("panels.set", panel(layer, armed, tone, layerPath(model)));
  const keep = async (changed) => {
    saveLayer(model, layer);
    await viewer.request("layers.set", layer);
    await show();
    if (changed) console.log(changed);
  };
  const { commands } = await viewer.request("commands.set", {
    commands: [
      { id: "pin", title: "Pin the next click", key: "p" },
      { id: "undo", title: "Take the last pin away", key: "shift+p" },
    ],
  });
  for (const command of commands) {
    if (command.refused) console.log(`${command.id} has no key: ${command.refused}`);
  }
  await show();

  viewer.on("command", async ({ command, value }) => {
    if (command === "pin" || command === "armed") {
      armed = command === "pin" ? true : value;
      await show();
    } else if (command === "tone") {
      tone = value;
      await show();
    } else if (command === "undo" && layer.items.length) {
      const gone = layer.items.pop();
      await keep(`${gone.title}: taken away.`);
    }
  });
  viewer.on("pick", async (pick) => {
    if (pick.layer === layer.id && pick.item) { // one of the pins: look at it
      await viewer.request("focus", { layer: layer.id, item: pick.item });
      return;
    }
    if (!armed || !pick.path) return;
    armed = false;
    const item = pinItem(layer, pick, tone);
    layer.items.push(item);
    await keep(`${item.title}, at ${item.shapes[0].at.join(", ")} mm. Type a note for it, or click on.`);
  });
  await viewer.subscribe(["pick"]);
  console.log("Press P in the viewer, then click where the pin goes. Ctrl-C to stop.");

  const lines = createInterface({ input: process.stdin });
  lines.on("line", async (line) => {
    const note = line.trim();
    if (!note || !layer.items.length) return;
    layer.items[layer.items.length - 1] = noted(layer.items.at(-1), note);
    await keep(`${layer.items.at(-1).title}: noted.`);
  });
  viewer.onclose = () => { // the viewer stopped, or the person disconnected this program
    console.log(`The viewer closed the connection. The pins are in ${layerPath(model)}.`);
    process.exit(0);
  };
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? "").href) await main();
