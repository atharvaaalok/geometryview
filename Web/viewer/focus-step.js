// Stepping the focus through annotation items, as ] and [ do and programs ask (focus.step): the
// engine (Engine/kit/focus.h, stepFocus), this page and the Mac app (Programs.swift) keep the same
// rules, each held to Tests/data/focus-step.json.

/**
 * The item `step` on from `focused` ({layer, item}, or null), as {layer, item}: through `layers`
 * as the Annotations list gives them ({id, shown, resolved, items: [{id}]}, items in the list's
 * order), those shown and resolved, and named by `within` where given, their items one list going
 * round. With nothing focused among them, the first, or the last stepping back. Null with nothing
 * to step to.
 */
export function stepFocus(layers, focused, step, within = null) {
  const items = layers.filter((l) => l.shown && l.resolved && (!within || within.includes(l.id)))
    .flatMap((l) => (l.items ?? []).map((i) => ({ layer: l.id, item: i.id })));
  if (items.length === 0 || step === 0) return null;
  const at = focused ? items.findIndex((i) => i.layer === focused.layer && i.item === focused.item) : -1;
  const by = Math.abs(step) % items.length;
  const next = at < 0 ? (step > 0 ? 0 : items.length - 1)
    : step > 0 ? (at + by) % items.length : (at + items.length - by) % items.length;
  return items[next];
}
