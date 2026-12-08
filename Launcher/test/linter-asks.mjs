// The geometry linter's four paused asks (ADR 0023, briefs 06 to 08), built as the linter would
// build them: a program on api/2 alone, asking the core for nothing of its own.
//
//   - Place shapes: each place of its finding draws its own shapes when the focus reaches it, and
//     they go when the focus leaves.
//   - A light hover: over its own finding's part, hover lights the part in its colour; elsewhere the
//     viewer's own hover, and no one is asked.
//   - A phantom: the part where it could be, see-through, open where cut, lined in a phantom pattern.
//   - Dimension stand-offs: a dimension and a line standing off the part's edges, the value set by
//     the label service.

import { boxMesh } from "./box-mesh.mjs";

export const kLit = "#20c040";

/// Starts the four on `client`, a session of protocol 2, for the part `picked` (as `pick` names
/// it) whose box is `box`. Gives what it heard and drew, kept up to date.
export async function lintAsks(client, picked, box) {
  const { min, max } = box;
  const middle = min.map((v, k) => (v + max[k]) / 2);
  const state = { place: 0, drawn: [], hovered: [], reports: {} };

  // Its finding: the part, with two places, each half its box.
  state.reports.layer = await client.request("layers.set", {
    schema: "geometryview.annotations/1", id: "lint", title: "Lint",
    items: [{ id: "wall", title: "Thin wall", emphasis: [{ target: { occurrence: picked.path }, tone: "caution" }],
              places: [{ title: "Low", frame: { min, max: middle } }, { title: "High", frame: { min: middle, max } }] }],
  });

  // Place shapes, drawn as its focus reaches each place, cleared as it leaves.
  client.on("focus", async (focus) => {
    if (focus.layer === "lint" && focus.place) {
      const [from, to] = focus.place === 1 ? [min, middle] : [middle, max];
      state.place = focus.place;
      state.reports.place = await client.request("draw.set", {
        id: "place", look: { colour: "#d03030", width: 2 }, items: [
          { kind: "line", points: [from, to], pattern: "dashed" },
          { kind: "point", at: to, shape: "diamond", size: 8 },
          { kind: "text", at: to, text: `Place ${focus.place}`, offset: [8, -8], align: "start" }] });
      state.drawn.push(focus.place);
    } else if (state.place) {
      state.place = 0;
      await client.request("draw.clear", { id: "place" });
      state.drawn.push(0);
    }
  });
  await client.subscribe(["focus"]);

  // A light hover over its own, the finding's part named as its own: lit in its colour.
  client.handle("hook.hover", ({ under }) => {
    state.hovered.push(under);
    return under.path ? { show: [{ target: { occurrence: under.path }, lit: kLit }] } : {};
  });
  state.reports.hooks = await client.request("hooks.set", { points: ["hover"], scope: "own",
                                                             targets: [{ occurrence: picked.path }] });

  // A phantom: the part's box moved along x by its width and a fifth.
  const shift = (max[0] - min[0]) * 1.2;
  const moved = (p) => p.map((v, k) => (k === 0 ? v + shift : v));
  state.reports.phantom = await client.request("draw.set", { id: "phantom", items: [
    { kind: "mesh", ...boxMesh(moved(min), moved(max), 0), colour: "#2060d0", opacity: 0.35, cap: false,
      edges: { pattern: "phantom", hidden: "faint" } }] });

  // Stand-offs: a dimension along the box's top front edge, a line along its top left one.
  state.reports.dimensions = await client.request("draw.set", { id: "dims", look: { colour: "#6040a0" }, items: [
    { kind: "dimension", from: [min[0], min[1], max[2]], to: [max[0], min[1], max[2]], offset: 24 },
    { kind: "line", points: [[min[0], min[1], max[2]], [min[0], max[1], max[2]]], offset: 12, pattern: "dashed" }] });
  return state;
}
