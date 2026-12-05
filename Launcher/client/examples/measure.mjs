#!/usr/bin/env node
// Measures between two points you click: the distance, drawn on the model as a dimension, and its
// parts along x, y and z in a panel. Built on picks: the viewer says where each click landed, in
// millimetres in the file's frame. Start GeometryView first (`npx geometryview`), then:
//
//   node measure.mjs [model.step]
//
// In the viewer's Programs view: "Measure" (M), then click the two ends. "Clear" takes the
// measurements away. Ctrl-C stops it, and its layer goes with it.

import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { connect } from "../index.mjs";

const round = (value) => Math.round(value * 1000) / 1000;

/// How far apart two points are, in all and along each axis, in millimetres.
export function measured(from, to) {
  const along = to.map((value, axis) => value - from[axis]);
  return { distance: Math.hypot(...along), along };
}

/// Millimetres as a drawing gives them: two decimals.
export const mm = (value) => `${value.toFixed(2).replace(/^-0\.00$/, "0.00")} mm`;

/// A measurement, as an item: the dimension between its ends, its value set by it, and the ends.
export function measureItem(n, from, to) {
  const { distance } = measured(from, to);
  const [a, b] = [from.map(round), to.map(round)];
  return {
    id: `m${n}`,
    title: `Distance ${n}: ${mm(distance)}`,
    tone: "reference",
    shapes: [
      { kind: "dimension", from: a, to: b, text: mm(distance), role: "measure" },
      { kind: "point", at: a, role: "measure" },
      { kind: "point", at: b, role: "measure" },
    ],
  };
}

/// The first end, shown while the second is waited for.
export function firstEnd(at) {
  return { id: "end", title: "First end", tone: "accent", shapes: [{ kind: "point", at: at.map(round), role: "measure" }] };
}

function panel(state) {
  const last = state.last;
  return {
    id: "measure",
    title: "Measure",
    rows: [
      {
        kind: "text",
        text: state.from ? "Click the second end." : state.armed ? "Click the first end." : "Press M, then click two points.",
      },
      ...(last
        ? [
            { kind: "value", key: "Distance", value: mm(last.distance) },
            { kind: "value", key: "Along x", value: mm(last.along[0]) },
            { kind: "value", key: "Along y", value: mm(last.along[1]) },
            { kind: "value", key: "Along z", value: mm(last.along[2]) },
          ]
        : []),
      { kind: "button", id: "clear", label: "Clear" },
    ],
  };
}

async function main() {
  const viewer = await connect({ client: { name: "measure", version: "1.0.0" } });
  if (process.argv[2]) await viewer.request("open", { path: resolve(process.argv[2]) });
  const layer = { schema: "geometryview.annotations/1", id: "measure", title: "Measurements", items: [] };
  const state = { armed: false, from: null, last: null, count: 0 };
  const show = async () => {
    const items = state.from ? [...layer.items, firstEnd(state.from)] : layer.items;
    await viewer.request("layers.set", { ...layer, items });
    await viewer.request("panels.set", panel(state));
  };

  const { commands } = await viewer.request("commands.set", { commands: [{ id: "measure", title: "Measure", key: "m" }] });
  if (commands[0]?.refused) console.log(`Measure has no key: ${commands[0].refused}`);
  await show();

  viewer.on("command", async ({ command }) => {
    if (command === "measure") {
      Object.assign(state, { armed: true, from: null });
    } else if (command === "clear") {
      Object.assign(state, { armed: false, from: null, last: null });
      layer.items = [];
    }
    await show();
  });
  viewer.on("pick", async (pick) => {
    if (!state.armed || !pick.point) return; // a click on nothing, or on a measurement
    if (!state.from) {
      state.from = pick.point;
    } else {
      state.last = measured(state.from, pick.point);
      layer.items.push(measureItem(++state.count, state.from, pick.point));
      console.log(`${layer.items.at(-1).title} (x ${mm(state.last.along[0])}, y ${mm(state.last.along[1])}, ` +
                  `z ${mm(state.last.along[2])})`);
      Object.assign(state, { armed: false, from: null });
    }
    await show();
  });
  await viewer.subscribe(["pick"]);
  console.log("Press M in the viewer, then click two points. Ctrl-C to stop.");
  viewer.onclose = () => { // the viewer stopped, or the person disconnected this program
    console.log("The viewer closed the connection.");
    process.exit(0);
  };
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? "").href) await main();
