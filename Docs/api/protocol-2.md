# The GeometryView protocol, version 2

`geometryview.api/2`: version 1 ([protocol-1.md](protocol-1.md)) and more, as ADR 0023 lays it out.
Its groups land milestone by milestone. This page says what a viewer offers now, and grows with them.

**Status: preview,** as version 1 is. The capability report says what a viewer offers.

**What is in it so far:**
- everything version 1 has: the same methods, events, limits and errors;
- **Drawing:** `draw.set` and `draw.clear`. Lines, points and text on the model or on the view,
  each in its own colour, width, pattern, opacity and hidden look, or the style's (below).

**Still to come,** in ADR 0023's milestones: appearance (colours, opacity and colour maps over the
parts), meshes and images in drawings, hooks, HTML panels, and storage.

## The handshake

A client that speaks both says so, newest first:

```json
{ "jsonrpc": "2.0", "id": 1, "method": "hello",
  "params": { "token": "…", "protocols": [2, 1], "client": { "name": "sim", "version": "0.1.0" } } }
```

**The viewer picks the newest it speaks.** Its capability report then says `"protocol": "2.0"`, and
adds:
- `groups`: the groups it offers, of `scene`, `appearance`, `drawing`, `text`, `views`, `events`,
  `hooks`, `ui`, `pictures` and `storage`;
- `drawing`: what drawings may be: `most` drawings a session, the item kinds, point shapes, hidden
  looks, named patterns, anchors and text layouts;
- `methods`: version 1's and `draw.set` and `draw.clear`.

A client that offers only `[1]` speaks version 1, and can't call version 2's methods (`-32601`).

## Drawing

A drawing is a list of items an extension draws, in its own look or the style's. It belongs to the
session that set it: only that session can replace or clear it, or hear of its items.

| Method | Params | Result |
|---|---|---|
| `draw.set` | A drawing: `{id, look, items}` | Its report (below). It replaces this session's drawing with the same `id`. |
| `draw.clear` | `{id}`, or `{}` for all of this session's | `{}`. `-32003` for an id this session hasn't set. |

```json
{ "id": "probe",
  "look": { "colour": "#d03030", "width": 2 },
  "items": [
    { "kind": "line", "points": [[0, 0, 0], [40, 0, 0], [40, 20, 0]], "pattern": "dashed" },
    { "kind": "point", "at": [40, 20, 0], "shape": "diamond", "size": 8 },
    { "kind": "text", "at": [40, 20, 0], "text": "Max 0.42 mm", "offset": [8, -8], "align": "start" },
    { "kind": "text", "at": [0, 0, 0], "text": "Inlet", "layout": "service", "tone": "accent" },
    { "kind": "line", "anchor": "view", "points": [[16, 16], [116, 16]], "colour": "#202020" }
  ] }
```

**The id** is 1 to 64 letters, digits and `. _ : -`.

### Items

| Kind | Fields | Draws |
|---|---|---|
| `line` | `points`: two or more; `closed`: back to the first | Strokes between the points |
| `point` | `at`; `shape`: `disc` (the default), `square`, `diamond` or `cross`; `size` in points: 6, or 10 for a cross | A dot, or a cross. It stands off a face by half its size, so one on a face shows whole. |
| `text` | `at`; `text`: 1 to 1,000 characters; `layout`, `size`, `offset`, `align` (below) | Text, on the engine's atlas |

**A point** is `[x, y, z]` in the model's units and the files' frame. On the view (`"anchor":
"view"`), it is `[x, y]`, in points from the view's top left.

**Text is laid out in one of two ways:**
- **`fixed`** (the default): just where it is put. `offset` moves it, `[right, down]` in points, and
  `align` sets which of its ends is at the point: `start`, `middle` (the default) or `end`. `size` is
  its height in points. Pins, labels and values that the layout service places keep clear of it.
- **`service`:** the label layout service places it, as layers' pins are placed. It gets a pin at
  the point, a label kept clear of the others, a leader, and counts where many crowd. It stays
  steady as the view turns. Text on the view can't use it.

### Looks

A look's fields can be on the drawing's `look`, for every item, or on an item, over the drawing's.
Whatever none gives is the style's.

| Field | What | Default |
|---|---|---|
| `colour` (or `color`) | `"#rrggbb"` or `"#rrggbbaa"` | The tone's colour |
| `tone` | One of the six: `note`, `accent`, `caution`, `critical`, `partner`, `reference`. The style's colour for it, as layers' tones are. An item's own colour or tone replaces the drawing's; given both, the colour is drawn. | `note` |
| `opacity` | 0 to 1, times the colour's own alpha | 1 |
| `width` | A line's, in points, above 0 and at most 100 | The style's |
| `pattern` | A line's: `solid`, `dashed`, `phantom` or `centre` (or a role's name, as layers' are); or a dash list, 1 to 8 lengths in points, on then off, an odd list repeated | Solid |
| `hidden` | How it shows where the model hides it: `dashed` (dashed, at half its opacity), `faint` (a third of its opacity), `hide`, or `over` (as where seen) | `dashed` |
| `lift` | Toward the eye, in points, 0 to 1,000, so it stands off a face it lies on | 0 |
| `anchor` | `model`, or `view`: over the model and its outlines, fixed on the view as the camera moves | `model` |
| `frame` | A target, as layers name one (`{"part"}`, `{"names"}` or `{"occurrence"}`, and `document`), whose frame the points are in: the item is drawn at each of its placements | The files' frame |

**Widths, sizes, patterns and offsets are in points,** so a drawing looks alike at any scale and on
any screen. The engine still draws it, as it draws the kit's marks, so it keeps the style's
quality.

### The report

```json
{ "drawing": "probe", "items": 5, "drawn": 4,
  "problems": [{ "item": 3, "status": "missing", … }],
  "skipped": ["Item 2: its colour is not \"#rrggbb\" or \"#rrggbbaa\"."] }
```

- **`drawn`:** the items drawn.
- **`skipped`:** items that can't be drawn, each with why. The rest are drawn, and the skipped keep
  their place, so the items' numbers stay the drawing's.
- **`problems`:** items whose `frame` didn't resolve, as layers' reports give a target's.
- **A drawing that can't be read at all is refused:** `-32602`, saying why. A drawing without an id
  or items, past a limit, or not JSON is refused this way.

### What a session hears

- **`hover` and `pick`** name an item of a drawing as `{drawing, item}`, `item` its place in
  `items`, to the session that drew it, and as `{}` to the others.
- **A click on a drawing's item** selects nothing and focuses nothing.
- **Pictures:** what the person sees includes every drawing. On a Mac, another view drawn by
  `gcli` includes this session's drawings.

### When drawings go

- **A session's drawings go when it closes,** unlike its layers: nothing would be left to clear
  them.
- **Every drawing goes with the files it was drawn over:** when everything closes, or `open`
  replaces what is open. A client that listens to `model` hears of both, and draws again.

### Limits

| What | Limit | Past it |
|---|---|---|
| Drawings a session | 64 | `-32002` |
| A drawing | 16 MB, 100,000 items, 1,000,000 points, 10,000 texts | `-32602` |
| A text | 1,000 characters | The item is skipped |
| A coordinate | 1,000 km, as 10⁹ model units | The item is skipped |

## Versions

As version 1's: additions raise the minor version (`2.0`, `2.1`, …). A viewer speaks version 1
beside version 2, and the handshake picks.
