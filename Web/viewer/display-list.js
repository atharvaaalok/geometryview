// The display list (gallery.h) as the page reads and sets it: its items decoded from the engine's
// memory, and a line of text placed where the core put its baseline. The gallery's painter and the
// detail card share these, as the Mac's do (GalleryView.setText).

export const kItemSize = 116; // GeoGalleryItem: 29 four-byte fields
export const kAscent = 1.025, kLine = 1.3; // IBM Plex Mono, in ems, as the core reckons

/** The `n` items of a display list at `base` in the module's memory `heap`. */
export function readItems(heap, base, n) {
  const view = new DataView(heap.buffer, base, n * kItemSize);
  const items = new Array(n);
  for (let i = 0; i < n; i++) {
    const o = i * kItemSize;
    const u = (k) => view.getUint32(o + k * 4, true);
    const f = (k) => view.getFloat32(o + k * 4, true);
    items[i] = {
      kind: u(0), flags: u(1), x: f(2), y: f(3), width: f(4), height: f(5),
      fill: u(6), stroke: u(7), shadow: u(8), lineWidth: f(9), radius: f(10),
      text: u(11), textLength: u(12), fontSize: f(13), tracking: f(14), weight: u(15), align: u(16),
      baseline: f(17), file: u(18), targetKind: u(19), target: u(20), key: u(21),
      group: u(22), line: f(23), column: u(24), columnLine: f(25),
      stickyTop: f(26), stickyUntil: f(27), lane: u(28),
    };
  }
  return items;
}

export function setBox(node, x, y, w, h) {
  const s = node.style;
  s.left = `${x}px`;
  s.top = `${y}px`;
  s.width = `${w}px`;
  s.height = `${h}px`;
}

/**
 * Where this browser sets a line's baseline below its top, for a size and weight, measured once in
 * `container` and kept in `cache`: browsers round a font's ascent to the pixel at some sizes, where
 * the core reckons 1.025 em.
 */
export function ascentOf(container, cache, size, weight) {
  const key = `${size}/${weight}`;
  let ascent = cache.get(key);
  if (ascent === undefined) {
    const line = document.createElement("div");
    line.className = "g-text";
    Object.assign(line.style, { position: "absolute", visibility: "hidden", left: "0", top: "0",
                                fontSize: `${size}px`, fontWeight: String(weight), height: `${kLine * size}px` });
    const probe = document.createElement("span");
    probe.className = "g-probe";
    line.append("M", probe);
    container.append(line);
    ascent = probe.getBoundingClientRect().bottom - line.getBoundingClientRect().top;
    line.remove();
    if (!(ascent > 0)) ascent = kAscent * size;
    // Kept only once the font is in, or it would keep a fallback's.
    if (document.fonts?.status === "loaded") cache.set(key, ascent);
  }
  return ascent;
}

/** Places a line of text in `node` as the core set it: its box `ascent` above its baseline. */
export function placeText(node, item, ascent, colour) {
  const size = item.fontSize;
  setBox(node, item.x, item.baseline - ascent, item.width + 1, kLine * size);
  const s = node.style;
  s.fontSize = `${size}px`;
  s.fontWeight = String(item.weight);
  s.letterSpacing = `${item.tracking}px`;
  s.color = colour;
  s.textAlign = item.align === 1 ? "center" : item.align === 2 ? "right" : "left";
}
