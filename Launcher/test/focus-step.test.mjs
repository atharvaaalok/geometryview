// Stepping the focus through annotation items, as the web viewer does for programs (focus.step):
// held to the cases the engine and the Mac app share (Tests/data/focus-step.json).

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { stepFocus } from "../../Web/viewer/focus-step.js";

const shared = JSON.parse(readFileSync(new URL("../../Tests/data/focus-step.json", import.meta.url), "utf8"));

test("the focus steps as the engine's ] and [ and the Mac app's do", () => {
  for (const { name, layers, focus, step, within, is } of shared.cases) {
    const listed = layers.map((l) => ({ ...l, items: l.items.map((id) => ({ id })) }));
    assert.deepEqual(stepFocus(listed, focus, step, within ?? null), is, name);
  }
});
