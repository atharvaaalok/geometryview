#!/usr/bin/env node
// Marks what you click: each part you click in the viewer becomes an item of a layer of this
// program's own, toned and listed in the Annotations card. Start GeometryView first
// (`npx geometryview`), then:
//
//   node mark-picks.mjs [model.step]
//
// Ctrl-C stops it; its layer stays until you close it in the viewer.

import { connect } from "../index.mjs";

const viewer = await connect({ client: { name: "mark-picks", version: "1.0.0" } });
const layer = { schema: "geometryview.annotations/1", id: "picks", title: "Picked", items: [] };
try {
  if (process.argv[2]) await viewer.request("open", { path: process.argv[2] });
  await viewer.request("layers.set", layer);
} catch (error) { // no model open, say: name one, or open one in the viewer first
  console.error(`${error.message}\nOpen a model in the viewer, or name one: node mark-picks.mjs model.step`);
  process.exit(1);
}

viewer.on("pick", async (pick) => {
  if (!pick.path) return; // nothing there, or one of the layer's own marks
  const id = `pick-${layer.items.length + 1}`;
  const item = { id, title: `${pick.name}, face ${pick.face}`, label: String(layer.items.length + 1),
                 emphasis: [{ target: { occurrence: pick.path }, tone: "accent" }],
                 shapes: [{ kind: "point", at: pick.point }] };
  layer.items.push(item);
  const report = await viewer.request("layers.patch", { id: "picks", items: { set: [item] } });
  console.log(`${id}: ${pick.name} at ${pick.point.map((v) => v.toFixed(1)).join(", ")} mm ` +
              `(${report.targets.ok} of ${layer.items.length} found)`);
});
await viewer.subscribe(["pick"]);
console.log("Click parts in the viewer to mark them. Ctrl-C to stop.");
viewer.onclose = () => { // the viewer stopped, or the person disconnected this program
  console.log("The viewer closed the connection.");
  process.exit(0);
};
