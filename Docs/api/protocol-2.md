# The GeometryView protocol, version 2

`geometryview.api/2`: version 1 ([protocol-1.md](protocol-1.md)) and more, as ADR 0023 lays it out.
Its groups land milestone by milestone. This page says what a viewer offers now, and grows with them.

**Status: preview,** as version 1 is. The capability report says what a viewer offers.

**What is in it so far:**
- everything version 1 has: the same methods, events, limits and errors;
- **Scene:** `scene.box`, `scene.faces`, `scene.mesh`, `scene.distance` and `scene.at`. The
  model's geometry measured as it is drawn: boxes from its points, each face's area, centre and
  normal, a part's triangles to colour, how far apart two things are, and the surface's normal
  under a point (below).
- **Appearance:** `appearance.set` and `appearance.clear`. The model's own parts and faces in a
  colour or a tone, fainter, hidden or lit, over the person's state (below).
- **Drawing:** `draw.set` and `draw.clear`. Lines, points, text and meshes on the model or on the
  view, each in its own colour, width, pattern, opacity and hidden look, or the style's; meshes
  coloured by a field through a colour map, with a legend (below).
- **Hooks:** `hooks.set`. What hover lights, what a click selects and what the detail card shows,
  answered by a program in place of the viewer's own, in the person's order (below).
- **Toolbar buttons:** a command's `toolbar`, a button in the viewer's toolbar (below).
- **HTML panels:** `html.show`, `html.hide` and `html.post`. A program's own page beside the view or
  in a sheet, sandboxed, talking to its program (below).
- **Extensions inside the viewer:** JavaScript the viewer runs in a sandbox of its own, speaking
  this protocol as a program does (below).
- **Packages:** how the person adds an extension, and what its code may reach: `package.read`,
  `storage.get` and `storage.set`, `files.read` (the bytes of a file open in the viewer, 0.12), and
  the launcher's `programs.list`, `programs.start` and `programs.stop`. [packages.md](packages.md)
  is their reference, and styles' as data.
- **Catalogues:** the launcher's `extensions.search`, `extensions.list`, `extensions.catalogues` and
  `extensions.propose`, which shows the person the install sheet in the viewer and answers what
  they chose. [catalogues.md](catalogues.md) is their reference, and the Extensions page's.

## The handshake

A client that speaks both says so, newest first:

```json
{ "jsonrpc": "2.0", "id": 1, "method": "hello",
  "params": { "token": "…", "protocols": [2, 1], "client": { "name": "sim", "version": "0.1.0" } } }
```

**The viewer picks the newest it speaks.** Its capability report then says `"protocol": "2.4"`, and
adds:
- `groups`: the groups it offers this session, of `scene`, `appearance`, `drawing`, `text`, `views`,
  `events`, `hooks`, `ui`, `pictures` and `storage` (`storage` to an extension or program known by
  its id, where the viewer keeps it);
- `scene`: the geometry queries it answers, and the most triangles one reads:
  `{"queries": ["scene.box", …], "triangles": 4000000}`;
- `appearance`: what appearances may give: `most` appearances a session, and what a part and a face
  may each be given;
- `drawing`: what drawings may be: `most` drawings a session, the item kinds, point shapes, hidden
  looks, named patterns, anchors and text layouts, and how others' meshes may show behind a focus
  (`focusMeshes`);
- `views`: the close views a session may set, `most` (0.13);
- `hooks`: the hook points a program may answer, and the time each answer has from outside, in
  milliseconds: `{"points": ["hover", "click", "card"], "budgetMs": {"hover": 50, "click": 200,
  "card": 200}}`;
- `methods`: version 1's, the `scene` queries, `appearance.set`, `appearance.clear`, `draw.set`,
  `draw.clear`, `draw.focus`, `draw.hover`, `hooks.set`, `views.set`, `views.clear`, `camera.back`,
  and the HTML panels';
- `events`: version 1's, `pointer` and `key` (0.13), `hooks.off`, and `host` (2.3).

A client that offers only `[1]` speaks version 1, and can't call version 2's methods (`-32601`).

**The report is the viewer's** (2.3): `host` names the viewer requests go to, the page, the Mac
app or the iPhone, and the GeometryView it is, and (2.4) `connected`, whether one is: with none, the
report is the hub's own. A Mac app older than the launcher is offered only what it does:
- **0.14's speaks 2.3:** its `describe` has no `style`, `projection` or `focus`.
- **0.12's speaks 2.1:** no `draw.focus`, `draw.hover`, `views.set`, `views.clear`, `camera.back`
  or `camera.frame`'s `turn`; no `scope`, `targets` or `faces` for `hooks.set`, nor
  `hooks.scopes`; no `pointer` or `key` events; no `dimension` items, nor the welcome's `views`,
  `drawing.mesh` and `drawing.focusMeshes`.
- **0.11's speaks 2.0:** no `files.read` either.
- **Asked for anyway,** each is `-32005`, saying which GeometryView offers it. So is a method the
  viewer answers it doesn't know.

**As the viewer changes** (2.4), a page reloaded or the Mac app joining or leaving, a session hears:
- **`host`,** whether subscribed or not, each time the viewer requests go to changes: as one joins,
  as another becomes the newest, and as the last one leaves, with `connected: false`. It is its
  capability report, as `hello` would answer now. The JavaScript clients keep `welcome` to it.
- **`model`,** if subscribed to it: the files the viewer now has open, as `describe` gives them,
  without paths to an extension inside; `{"files": []}` for none, and as the last one leaves.

**With no viewer connected** (2.4), what a viewer that joins is shown, a session may set and clear,
as version 1's layers ([protocol-1.md](protocol-1.md), "With no viewer connected"):
- **Kept in order, and shown when one joins:** layers, drawings, appearances, views, a session's
  section, `draw.focus` and `draw.hover`, and HTML panels.
- **Answered as not shown yet:** `draw.set` with `{drawing, shown: false}`, `appearance.set` with
  `{appearance, shown: false}`, `views.set`, `section`, `draw.focus` and `draw.hover` with
  `{shown: false}`, `html.show` with `{shown: false}`; a clear with `{}`.
- **Checked when shown:** a drawing or appearance the viewer then refuses whole is let go, and its
  report isn't sent. A section's planes are checked as asked.
- **Still `-32004`:** what needs the viewer's answer: `describe`, `structure`, `pick`, `picture`,
  the camera, `focus` of a layer's item, the scene's queries and `files.read`.

## Scene

The geometry queries measure the model as it is drawn: the triangles the viewer shows, in
millimetres, in the files' frame, each part where its placement puts it. The viewer reads each
body's triangles from its cache when asked, and keeps nothing once it answers. On the page, they
are read from the copy of the cache file the browser keeps (below). Without a viewer, `gcli measure
<cache file> <method> [params]` answers the same, all but `scene.at`, and an AI app's
`measure_model` tool asks them in its words.

| Method | Params | Result |
|---|---|---|
| `scene.box` | `{nodes, document?}` | `{boxes: [{document, node, min, max, exact}]}` |
| `scene.faces` | `{node, document?}` | `{document, node, faces: [{face, area, center, normal?, kind?}]}` |
| `scene.mesh` | `{node, document?, encoding?}` | `{document, node, positions, triangles, faces, faceIds}` |
| `scene.distance` | `{a, b}` | `{distance, from, to}` |
| `scene.at` | `{x, y}` | `pick`'s result, and `normal` |

`node` is a node's number, as `structure` and `pick` give them; `document` is the open file's
place, from 0, and the first if it isn't given.

**`scene.box`** gives each node's box: the box of its points, placed. A node names its whole
subtree. Where its geometry hasn't arrived yet, or it would take more than the triangles a query
may read, its box is the looser one its parts' boxes make, and `exact` is `false`. A node with
nothing to measure has `min` and `max` null.

**`scene.faces`** measures each face of one body: a body's node, or a part's that has one body.

```json
{ "document": 0, "node": 12, "faces": [
    { "face": "#203", "kind": "plane", "area": 412.5, "center": [10, 4.2, 30], "normal": [0, 0, 1] },
    { "face": "#204", "kind": "cylinder", "area": 96.1, "center": [12, 0, 18.5] } ] }
```

- `face` names it as layers do: `"#id"`, the file's id, where the file keeps them (a STEP file);
  else its number in the body (an STL file's regions).
- `area` is in square millimetres, and `center` the middle of its triangles, by area.
- `normal` is there where the face is flat: every point's normal within a thousandth of a radian
  of the others'.
- `kind`, where the file says, is the surface's: `plane`, `cylinder`, `cone`, `sphere`, `torus`,
  `revolution`, `extrusion`, `bspline`, `offset` or `other`. A STEP file says; an STL file
  doesn't. A file imported by a version before the queries leaves it out until it is imported
  again.

**`scene.mesh`** gives a node's triangles, placed, to colour by values of a program's own and show
again as a `draw.set` mesh. `positions` is x, y, z for each point; `triangles`, three points each;
`faces`, each triangle's index into `faceIds`, which names each face as `{node, face}`, the body's
node and the face as `scene.faces` names it. A point on two faces is there twice. With
`"encoding": "base64"`, `positions` is the base64 of little-endian float32s, and `triangles` and
`faces` of uint32s: a third the size of JSON's numbers.

**`scene.distance`** gives how far apart two targets are, named as layers name them, each with
`document` for a file other than the first; with `faces`, those faces alone. `from` is the nearest
point on `a`, and `to` on `b`. Where they touch or cross, `distance` is 0, and `from` and `to` are a
point they share.

```json
{ "a": { "names": ["drive", "gear"] }, "b": { "part": "#41", "faces": ["#880"] } }
→ { "distance": 1.75, "from": [10, 2, 3], "to": [11.75, 2, 3] }
```

**`scene.at`** is `pick` (in points from the view's top left), and, where the point is on a part,
`normal`: the surface's there, pointing out of the face, blended from its triangle's corners as
the view lights it.

**How exact:** each answer is as exact as the triangles drawn: a curved face's area is a little
less than the surface's, and a distance between curved faces may be off by as much as the
triangles stray from the surface. The finest triangles the viewer can read are used: on the page,
those of the cache file it keeps, which may be coarser than those it draws once the view is
refined.

**Limits and errors:**
- A query reads at most 4,000,000 triangles (the report's `scene.triangles`): past it, `-32002`,
  with how many it would read. `scene.box` answers past it with looser boxes instead.
- An answer is at most 16 MB: past it, `-32002`; ask for less, or for a mesh in base64.
- A node or target that names nothing, or a body asked of a part of several: `-32602`.
- No model open: `-32004`.
- A body whose geometry hasn't arrived, or a page with no copy of its cache file to read, as when
  the browser keeps no storage for it: `-32005`.

## Appearance

`appearance.set {id, items}` shows the model's own parts and faces as its items say, in place of
this session's appearance `id`. `appearance.clear {id}` takes it away, and `appearance.clear {}`
all of this session's.

```json
{ "id": "heat", "items": [
    { "target": { "part": "#41" }, "colour": "#d03030" },
    { "targets": [{ "names": ["drive", "housing"] }, { "part": "#7" }], "opacity": 0.3 },
    { "target": { "occurrence": ["#1", "#12"], "faces": ["#203"] }, "tone": "accent", "lit": true },
    { "target": { "names": ["drive", "cover"] }, "hidden": true } ] }
```

**An item** names what it shows with `target` or `targets`, as layers name them
([annotations-1.md](annotations-1.md)), with `document` for a file other than the first. It gives
any of:

| Field | What it gives | A part | A face |
|---|---|---|---|
| `colour` (or `color`) | `#rrggbb`, drawn as a file's colour is, in every style; `#rrggbbaa`'s alpha is its opacity if none is given | ✓ | |
| `tone` | The style's colour for a tone; a colour in the same item wins | ✓ | ✓ |
| `opacity` | 0 to 1: fainter, in its own colour, as a ghost is drawn, but still found by the pointer, as a ghost isn't; on a part the person ghosts, the ghost's opacity times this; 0 hides it | ✓ | |
| `hidden` | `true` hides it; `false` undoes an earlier item's hiding, never the person's | ✓ | ✓ |
| `lit` | `true` lights it as hover lights a part; `"#rrggbb"`, in that colour rather than the style's (0.13) | ✓ | ✓ |
| `quiet` | `true`: the style's quiet look, with a trace of the part's own colour from 0.15, as the kit draws the parts beside a focus; `false`: the part's own look again, over an earlier item's; a colour or tone in the same item wins (2.3) | ✓ | |

An item that gives a face a colour or an opacity is skipped, and said. **Lit colours:** seven
can show at once; past them, parts are lit in the style's colour. A face lit in a colour takes it
for its whole part: two faces of one part lit in two colours show the later's.

**What wins:**
- **Fields apart:** a later item, or a later appearance, wins over an earlier one for each field
  it gives, and leaves the others as they were. An appearance set again goes after every other.
- **Over the person's state and the layers:** a colour or tone wins over a layer's tone. Hiding
  and fading add to what the person hid and ghosted; the person's own state is never written, and
  the person's selection still shows.
- **Nothing given is nothing changed:** with no appearance, GeometryView looks as it does.

**The report** says how many items there are, how many were applied to something, the targets
that didn't resolve, and the items skipped:

```json
{ "appearance": "heat", "items": 4, "applied": 3,
  "problems": [{ "item": 2, "target": 0, "status": "missing", "step": 1 }],
  "skipped": ["Item 3: its colour is not \"#rrggbb\" or \"#rrggbbaa\"."] }
```

A problem may add `missingFaces` (face ids the part doesn't have) and `unreadFaces` (faces whose
geometry hasn't arrived). Targets resolve again whenever the files open change.

**When appearances go:** as drawings do, below: with the session, and with the files they were
over. Pictures include them as they include drawings.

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
| `line` | `points`: two or more; `closed`: back to the first; `offset` (below, "A dimension"); `arrows`: `start`, `end` or `both` (2.3) | Strokes between the points, an arrow at the ends `arrows` names |
| `point` | `at`; `shape`: `disc` (the default), `square`, `diamond` or `cross`; `size` in points: 6, or 10 for a cross | A dot, or a cross. It stands off a face by half its size, so one on a face shows whole. |
| `text` | `at`; `text`: 1 to 1,000 characters; `layout`, `size`, `offset`, `align` (below) | Text, on the engine's atlas |
| `mesh` | `positions`: `x, y, z` a point, flat, three points or more; `triangles`: three indices into them a triangle, counter-clockwise seen from outside; `cap`, `outline`, `edges`, `field` (below) | A surface in the model, drawn as parts are (below) |
| `legend` | `at`: `[x, y]` on the view; `range`; `map`, `title`, `ticks`, `bar`, `direction`, `size` (below) | A key to a colour map: a bar of its colours, ticked, with values and a title |
| `dimension` | `from`, `to`: points in the model; `offset`, `text`, `size`, `side` (below) | A dimension line between them, an arrow at each end, its value beside it |

**An item's `id`**, if it has one, is 1 to 64 letters, digits and `. _ : -`, another than its
drawing's other items'. A mesh with an id keeps its points: drawn again by its id alone, with no
`positions` or `triangles`, it has those it had in the drawing's last version (below, "A time
step").

**A point** is `[x, y, z]` in the model's units and the files' frame. On the view (`"anchor":
"view"`), it is `[x, y]`, in points from the view's top left.

**A mesh** is drawn as the model's parts are: shaded, outlined in the style, cut by a section, in
its colour or tone. Below an opacity of 1 it is see-through, and the pointer passes through it to
what lies behind, as through a part the person ghosts (a part an appearance fades, the pointer
still finds). It is none of the files' parts: it has no place in the
tree, isn't framed or counted, and a click on it selects nothing. `width`, `pattern`,
`hidden` and `lift` are its own edges' (below), and it can't be on the view. Its triangles are packed into
pieces the renderer draws, beside the layers' meshes. Together they have room for 2,000,000 points,
4,000,000 triangles, 200,000 meshes and 2,000,000 placements; a mesh past that room is left out.
Drawn again with other points or triangles, a mesh is packed again; with only another look or
field, it isn't.

**A mesh's cap, outline and edges** say how it is cut and lined, beside its colour:

| Field | What | Default |
|---|---|---|
| `cap` | `false`: open where a section cuts it, its inside showing, as a surface's is, rather than capped | `true` |
| `outline` | `false`: no outline round it, against the background or what lies behind it; a part in front of it keeps its own | `true` |
| `edges` | `false`: none of its edges; or a look of their own, `{colour or tone, opacity, width, pattern, hidden, lift}`: its creases, its border and its outline drawn as lines of its own, each field the mesh's where not given, at an opacity of 1 | The style's |

A phantom, a part where it could be, is see-through, open where cut, and lined in a pattern:

```json
{ "kind": "mesh", "positions": [...], "triangles": [...], "colour": "#2060d0", "opacity": 0.35,
  "cap": false, "edges": { "pattern": "phantom", "hidden": "faint" } }
```

- **Its creases** are where its faces meet at 30 degrees or more, as the importer groups a mesh's
  triangles into faces, and where more than two meet; its border, where a triangle has no
  neighbour. They are found once, as it is drawn, and kept with a mesh kept by its id. For a mesh
  of 102,400 triangles that takes 17 ms, on an Apple M4 Max.
- **Its outline in its own look** is found again whenever the view turns, where the mesh turns
  from facing the eye to facing away, so a curved mesh's sides keep it. For the same mesh, 0.18 ms
  a view. Without `edges`, the outline is the style's, as a part's.
- **Its lines are its item's:** hovered or picked, they are the mesh, as its surface is. A section
  cuts them where it cuts the mesh. Drawn with `edges`, the mesh has no edges or outline of the
  style's.
- **The welcome says so:** `drawing.mesh` lists `cap`, `edges` and `outline`. A viewer before 0.13
  lists none, and draws the mesh as the style does.

**A mesh's field** colours it by values at its points, in place of its colour or tone:

```json
{ "kind": "mesh", "positions": [0, 0, 0, 40, 0, 0, 40, 20, 0, 0, 20, 0], "triangles": [0, 1, 2, 0, 2, 3],
  "field": { "values": [0, 120, 350, 80], "map": "viridis", "range": [0, 350] } }
```

| Field | What | Default |
|---|---|---|
| `values` | One a point, in the order of `positions`, each within 10³⁰ | (needed) |
| `map` | A name the welcome's `drawing.maps` lists: `viridis`, `inferno` (both perceptually even), `coolwarm` (diverging) or `grey`; or 2 to 64 colours `"#rrggbb"`, evenly spaced | `viridis` |
| `range` | `[low, high]`, the values at the map's two ends; values past them take the end's colour | The values' least and greatest |

- **Between points the value is blended,** so a colour on a face lies between its corners'. The
  map's colours are drawn as they are given, shaded by the style's light; in Blueprint and
  Technical, whose parts have no colour, a field keeps its colours.
- **Points at the same place share the first's value:** a mesh is welded where its points meet.
- **A new time step is a new field:** drawn again with the same positions and triangles and other
  values, the mesh isn't packed again, and only its values reach the GPU. Give the mesh an id and
  send its values alone (below).

**A dimension** measures from one point to another in the model, as a drawing does:

```json
{ "kind": "dimension", "from": [0, 0, 0], "to": [120, 0, 0], "offset": 24 }
```

- **Its line stands off its points** by `offset`, in points, square to itself on the screen,
  toward the side facing up the screen; a negative offset, the other way. An extension line runs
  out from each point, from a small gap off it to just past the line. Without an offset, the line
  is drawn between the points, with no extension lines.
- **Its side (2.3)** is a direction in the model, `[x, y, z]`: given, the line stands off toward it
  as each frame sees it, in place of up the screen, so turning the view doesn't swing it across
  what it measures. A negative offset still goes the other way. Seen end on, or along the line, the
  side says nothing, and up the screen decides. It is three finite numbers, not all 0, at least a
  degree off the line.
- **Its value** is `text`, or the distance between its points in the model's units: four
  significant figures, no trailing zeros, no unit (`120`, `12.5`, `0.3333`), or three with a power
  of ten past 10⁵ or below 10⁻³. `text` is drawn as given, in place of it. `size` is its height in
  points.
- **Where its value goes:** the label service sets it beside its line on the line's far side from
  its points, as the kit's dimensions are set, with no pin: above a line standing off up, below one
  standing off down (2.3; before, always up the screen), and up the screen without an offset. Where
  it can't fit, it goes on the near side, or slides in from the view's edge, or is left out, the
  line still drawn. It never goes over its own line.
- **A short span (2.3)**, under 22 points on the screen, has its arrows outside, pointing in, and
  its line runs on 6 points past each arrow, as on a drawing. Its value goes between the points if
  it fits, else beside the line, in line past an arrow.
- **Its look is its own:** colour or tone, opacity and width are its line's, its arrows' and its
  value's. `pattern`, `hidden` and `lift` are its line's.
- **It can't be on the view:** text there is placed where it is put.
- **A line stands off its points too,** given an `offset`: each of its strokes square to itself on
  the screen, so a line along a part's edge can be drawn beside it, not on it.
- **A line's arrows (2.3):** `arrows` puts an arrowhead at its first point (`start`), its last
  (`end`) or both, pointing out of the line, drawn as a dimension's are, in the line's look. A
  closed line refuses it, as does another kind of item.

**A legend** is always on the view, `at` its top left, in points from the view's top left:

```json
{ "kind": "legend", "at": [16, 40], "map": "viridis", "range": [0, 350], "title": "von Mises (MPa)",
  "ticks": 5 }
```

| Field | What | Default |
|---|---|---|
| `range` | `[low, high]`, the values at the map's ends, as the field's | (needed) |
| `map` | As a field's | `viridis` |
| `title` | 1 to 1,000 characters, above the bar | None |
| `ticks` | A count, 2 to 11, evenly from low to high; or up to 11 values within the range | 5 |
| `bar` | `[width, length]` in points, each 1 to 1,000 | `[12, 160]` |
| `direction` | `up`, low at the bottom, its values to the right; or `right`, low at the left, its values below | `up` |

Its outline, ticks and text are in its colour or tone, and `size` is its text's height. A value is
written in four figures, or three with a power of ten past 10⁵ or below 10⁻³. To key a field, give
the legend the field's `map` and `range`: a field without a range has none to share.
- **`fixed`** (the default): just where it is put. `offset` moves it, `[right, down]` in points, and
  `align` sets which of its ends is at the point: `start`, `middle` (the default) or `end`. `size` is
  its height in points. Labels and values that the layout service places keep clear of it, and a
  pin under it is left out, as under the view cube.
- **`service`:** the label layout service places it, as layers' pins are placed. It gets a pin at
  the point, a label kept clear of the others, a leader, and counts where many crowd. It stays
  steady as the view turns. Text on the view can't use it.

### A time step

A simulation's results change each step; its mesh, often, doesn't. Set the mesh once, with an id,
and then each step its values alone:

```json
{ "id": "sim", "items": [
  { "kind": "mesh", "id": "wing", "positions": [...], "triangles": [...],
    "field": { "values": [...], "map": "inferno", "range": [0, 350] } },
  { "kind": "legend", "at": [16, 40], "map": "inferno", "range": [0, 350], "title": "Stress (MPa)" } ] }

{ "id": "sim", "items": [
  { "kind": "mesh", "id": "wing", "field": { "values": [...], "map": "inferno", "range": [0, 350] } },
  { "kind": "legend", "at": [16, 40], "map": "inferno", "range": [0, 350], "title": "Stress (MPa)" } ] }
```

- **Values alone** are read and found at the mesh's packed points, and only they reach the GPU.
  Without the id, the same step sends and reads the positions and triangles again, to find them
  the same.
- **A new shape is packed again:** a deformed mesh, or one that changes its triangles, is welded
  and cut into the renderer's pieces as a new part. The last shape stays drawn until the new one
  is, so steps never flicker. Each shape packed is a file in the cache, which keeps to its budget.
- **Keep the range:** give `range`, the same each step. Without it each step's colours run over
  its own least and greatest values, and the same colour means another value from step to step.

What a step costs, for a sheet of 90,000 points and 178,802 triangles on an Apple M4 Max, the page
in Chrome:

| A step | Sent | In the engine, native | `draw.set` through the launcher to the page |
|---|---|---|---|
| Values alone, the mesh kept by its id | 0.77 MB | 5 ms | 16 ms |
| Values, with the same positions and triangles | 7.2 MB | 42 ms | 246 ms |
| A new shape | 7.2 MB | 42 ms, then packed in 76 ms | 246 ms, then packed: drawn some 320 ms after it was sent |

Send what changed: on the page, a simulation over a fixed mesh can play some sixty steps a second,
and one whose shape changes about three.

### Looks

A look's fields can be on the drawing's `look`, for every item, or on an item, over the drawing's.
Whatever none gives is the style's.

| Field | What | Default |
|---|---|---|
| `colour` (or `color`) | `"#rrggbb"` or `"#rrggbbaa"` | The tone's colour |
| `tone` | One of the six: `note`, `accent`, `caution`, `critical`, `partner`, `reference`. The style's colour for it, as layers' tones are. An item's own colour or tone replaces the drawing's; given both, the colour is drawn. | `note` |
| `opacity` | 0 to 1, times the colour's own alpha | 1 |
| `width` | A line's, in points, above 0 and at most 100 | The style's |
| `pattern` | A line's: `solid`, `dashed`, `phantom` or `centre` (or a role's name, as layers' are); or a dash list in points, on then off: 2, 4, 6 or 8 lengths, or 1 or 3, which repeat ([4] is 4 on, 4 off) | Solid |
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
  "missingGlyphs": [{ "item": 4, "count": 2 }],
  "skipped": ["Item 2: its colour is not \"#rrggbb\" or \"#rrggbbaa\"."] }
```

- **`drawn`:** the items drawn.
- **`skipped`:** items that can't be drawn, each with why. The rest are drawn, and the skipped keep
  their place, so the items' numbers stay the drawing's.
- **`problems`:** items whose `frame` didn't resolve, as layers' reports give a target's.
- **`missingGlyphs`** (0.13): items whose text has characters the labels' atlas lacks, drawn as
  `?`, and how many; the first 1,000 such items.
- **Checking a drawing:** `geometryview annotate-check model.step --drawings drawings.json` draws
  a list of these params in every view, style and size, and holds their text to the label
  layout's checks ([EXTENDING.md](../EXTENDING.md), "Checking a layer or drawings").
- **A drawing that can't be read at all is refused:** `-32602`, saying why. A drawing without an id
  or items, past a limit, or not JSON is refused this way.

### What a session hears

- **`hover` and `pick`** name an item of a drawing as `{drawing, item}`, `item` its place in
  `items`, to the session that drew it, and as `{}` to the others.
- **A click on a drawing's item** selects nothing and focuses nothing.
- **Pictures:** what the person sees includes every drawing. On a Mac, another view drawn by
  `gcli` includes this session's drawings.

### Focus and hover (0.13)

What the viewer does for its own annotations' items, a session may do for its drawings' items:

| Method | Params | Result |
|---|---|---|
| `draw.focus` | `{drawing, item, meshes?}`, or `{}` to leave it | `{}`. `-32003` for a drawing this session hasn't set; `-32602` for an item it hasn't. |
| `draw.hover` | `{drawing, item}`, or `{}` for none | `{}`, as `draw.focus`'s. |

- **`draw.focus`:** the item stands out; every other item's lines, points and texts step back to
  30%, the viewer's annotations' and other drawings' alike, but those on the view. `meshes` says
  how the other items' meshes show: `quiet` (the style's quiet look, no colour or field),
  `glass` (ghosted), `hidden`; as they are, if none. The model's own parts are left as they are:
  an appearance fades them.
- **`draw.hover`:** the item's label is laid out first, and shown though crowded, as the pointer
  over it would show it.
- **One of each at a time:** the last set, by any session, until it is left. The person's focus on
  an annotation comes first, and the session's shows again once it is left.
- **They go with their drawing,** as it is cleared, and with the session.
- **Another viewer shows the same:** one that becomes the viewer requests go to, a page reloaded
  or the Mac app joining, is shown every session's layers, drawings, appearances and views in the
  order they were set, what was still on its way to the last one too, and the one focus and hover
  that show now.

```json
{ "jsonrpc": "2.0", "id": 9, "method": "draw.focus",
  "params": { "drawing": "findings", "item": 3, "meshes": "quiet" } }
```

### When drawings go

- **A session's drawings go when it closes,** unlike its layers, which stay until the same program
  runs again ([protocol-1.md](protocol-1.md)): nothing would be left to clear them.
- **Every drawing goes with the files it was drawn over:** when everything closes, or `open`
  replaces what is open. A client that listens to `model` hears of both, and draws again.

### Limits

| What | Limit | Past it |
|---|---|---|
| Appearances a session | 64 | `-32002` |
| An appearance | 16 MB, 100,000 items, 200,000 targets | `-32602` |
| Drawings a session | 64 | `-32002` |
| A drawing | 16 MB, 100,000 items, 1,000,000 points, 10,000 texts, 2,000,000 triangles, 16 legends | `-32602` |
| A text | 1,000 characters | The item is skipped |
| A coordinate | 1,000 km, as 10⁹ model units | The item is skipped |
| Views a session | 8 | `-32002` |

## Views (0.13)

A session may frame a part of the model and come back from it, and show a close view beside the
main one, as the viewer does for an annotation's item it focuses.

| Method | Params | Result |
|---|---|---|
| `camera.frame` | Version 1's `{box, from?, fly?}`, and `turn` | `{}`. With `turn: true`, the view turns about `box` from then on, and the first such framing keeps the view it left. |
| `camera.back` | `{fly?}` | `{}`. Back to the view the first framing with `turn` left, if one is kept, flying unless `fly` is false; the view turns about everything shown again. |
| `views.set` | `{id, at, size, letter?}` | `{}`. A close view of `size` millimetres across about the point `at`, its spot and its frame marked with `letter` (1 to 3 letters or digits, `A` if none), in place of this session's view with the same id. |
| `views.clear` | `{id}`, or `{}` for all of this session's | `{}`. `-32003` for an id this session hasn't set. |

- **One close view shows,** in a corner of the clear view: the person's focused annotation's, if
  it has one, else the last set by any session. It looks as the main view looks; the labels keep
  clear of it, and the pointer passes over its square. None shows while its spot is behind the
  eye, or the main view already shows the spot as large.
- **Views go with the session,** and when everything closes; the kept view of `camera.back`, too.
- **A section (2.3)** is the session's own: version 1's `section {planes}` shows its planes in
  place of the person's while the session lives. The person's own section is kept, and shows again
  when the session sends `{"planes": []}`, or goes. If the person changes their section meanwhile,
  theirs shows, and the session's is gone. A focused annotation's section shows over either. The
  last session to send one shows, on a viewer that comes later too (a page reloaded, the Mac app
  joining), and none once the launcher goes. A session speaking version 1 sets the person's
  section, as before.
- **Pictures** of a view of their own leave views, focus and hover out.

```json
{ "jsonrpc": "2.0", "id": 10, "method": "camera.frame",
  "params": { "box": { "min": [10, 0, 4], "max": [14, 3, 8] }, "fly": true, "turn": true } }
{ "jsonrpc": "2.0", "id": 11, "method": "views.set",
  "params": { "id": "fillet", "at": [12, 1.5, 6], "size": 2.5, "letter": "B" } }
{ "jsonrpc": "2.0", "id": 12, "method": "camera.back", "params": {} }
```

## Events (0.13)

`subscribe` takes two events more in version 2, beside version 1's:

| Event | Params | When |
|---|---|---|
| `pointer` | `{kind, x, y, button?, buttons, modifiers, under}` | The person pressed (`down`), moved (`move`) or released (`up`) the pointer in the view. |
| `key` | `{key, modifiers}` | A key neither the viewer nor any program's command took: a letter or a digit, with or without shift. |

```json
{ "jsonrpc": "2.0", "method": "pointer",
  "params": { "kind": "down", "x": 412.5, "y": 230, "button": "left", "buttons": ["left"],
              "modifiers": ["shift"], "under": { "drawing": "findings", "item": 3 } } }
{ "jsonrpc": "2.0", "method": "key", "params": { "key": "k", "modifiers": [] } }
```

- **Where:** `x` and `y` in points from the view's top left, as `pick` takes them. `button` is the
  one pressed or released, `left`, `right` or `middle`; `buttons`, those held after it; `modifiers`,
  of `shift`, `control`, `alt` and `command`.
- **`under`:** what hover found there, as a hook is asked it: a part, with its `face`; an
  annotation item; this session's own drawn item as `{drawing, item}`, another's as `{}`; or
  `{}` for nothing.
- **A move at most once a frame,** the last, once hover has found what is under it. A press is
  said before the viewer acts on it; a release, after. A session behind hears the newest move, and
  every press and release.
- **Nothing is taken:** the viewer still turns, selects and hovers as it would. A program that
  wants a click for itself answers the `click` hook (below); taking the pointer whole, to drag a
  handle of its own, is not yet offered.

## Hooks

A hook point is something the viewer does that a program may do instead: what hover lights, what
a click selects, and what the detail card shows. `hooks.set {points}` says which this session answers, in place of those it
answered before; `hooks.set {"points": []}` none.

```json
{ "jsonrpc": "2.0", "id": 4, "method": "hooks.set", "params": { "points": ["hover", "click"] } }
→ { "points": { "hover": "owner", "click": "owner" } }
```

Each point is `"owner"`, asked first, or `"waiting"` behind another program (below, "One owner a
point").

**The viewer asks, and the program answers.** At each point, the launcher sends the program a
request of its own, with an id, and the program answers it as the viewer answers the program's:

```json
{ "jsonrpc": "2.0", "id": "hook-12", "method": "hook.hover",
  "params": { "under": { "document": 0, "node": 7, "name": "bolt", "path": ["#41", "#57"],
                         "part": 9, "partPath": ["#57"], "face": 2 } } }
← { "jsonrpc": "2.0", "id": "hook-12",
    "result": { "show": [{ "target": { "part": "#57" }, "colour": "#2060d0", "opacity": 0.3, "lit": true }] } }
```

| Point | Asked with | Answers | Without an answer |
|---|---|---|---|
| `hook.hover` | `under`: what is under the pointer, as a `pick` says it without its point, each time it changes | `{"show": [items]}`: appearance items (above), shown while the pointer stays; `{"show": [items], "default": true}`: the viewer's hover, and these shown too (2.3); `{}`: nothing lit | The viewer's hover: the part lit, a layer's item previewed |
| `hook.click` | `under`, and `shift`: whether the click adds to the selection | `{"select": [targets]}`: what is selected, in place of the selection; `{}`: nothing changes | The viewer's click: the part selected, a layer's item focused |
| `hook.card` | `selection`, as the `selection` event gives it, its first 16; `focus`, `{layer, item}`, if an item is focused; each time either changes | `{"title", "rows": [rows]}`: the detail card, its rows as a panel's ([protocol-1.md](protocol-1.md), "Commands and panels"), under the program's name; `{}`: no card | The viewer's card: a focused item's facts and steps, or none |

`under` names a part as `pick` does, an item of a layer as `{layer, item}`, an item of this
session's drawing as `{drawing, item}`, and anything else, or nothing, as `{}`. Any point may be
answered `{"default": true}`: what the viewer does without the hook. Hover's may give `show` too
(2.3): the viewer's own hover stays, and the items show beside it, while the pointer stays; no
program after it in order is asked. Before 2.3, a `show` with `default` was let go.

**A session's own (0.13).** `hooks.set` may say what hover and clicks are asked about:

```json
{ "method": "hooks.set", "params": { "points": ["hover"], "scope": "own",
                                     "targets": [{ "part": "#57" }, { "names": ["drive", "cover"] }] } }
```

| Param | What | Default |
|---|---|---|
| `scope` | `all`: asked over everything, as before; `own`: only over this session's own items, its drawings' and its layers', and the parts its `targets` name | `all` |
| `targets` | With `own`: up to 1,000 targets, as layers name them, with `document` for a file other than the first; the parts within each are its own | None |
| `faces` | Asked again as the pointer moves from face to face of a part; `false`, only as it moves to another body | `true` for `all`, `false` for `own` |

- **Elsewhere, nothing waits:** over what no session's scope takes in, the viewer's own hover and
  click happen at once, as with no hook, and no one is asked. Those whose scope does take it in
  are asked; the rest are passed over.
- **The card** is asked of a session scoped to its own only when the item focused is one of its
  layers'.
- **The Annotations list too:** hovering a row of a layer's item asks hover, as the pointer over the
  item would, with `under` `{layer, item}`. A session scoped to its own is asked of its own
  layers' rows.
- **Asked by body,** the answer shown stays while the pointer crosses a face's edge. Asked by face,
  it stays until the next answer comes, so hover doesn't blink there either.
- **The welcome says so:** `hooks.scopes` lists `all` and `own`. A viewer before 0.13 asks of
  everything, and refuses neither `scope` nor `targets`: it doesn't read them.

**A card's controls** (toggles, choices and buttons) tell the program as a panel's do: a `command`
event, `{"command": "thin", "panel": "card", "value": true}`.

**In time or not at all.** An answer has 50 ms for hover and 200 ms for a click, from the moment
the viewer asks:
- **Hover:** nothing is lit while the answer is awaited. Past its time, the viewer's own hover
  shows, and the answer, when it comes, replaces it if the pointer is still over the same thing.
- **Click:** nothing is selected while the answer is awaited. Past its time, the viewer's own
  click is done, and the answer is not used.
- **Card:** the card shown stays while the answer is awaited. Past its time, the viewer's card
  shows, and the answer, when it comes, replaces it if the selection and focus are still the same.
  The person may fold the card to its head (0.17): yours then shows your name and its `title`
  alone, its rows and controls waiting for it to open. Put what matters most in the `title`.
- **All at once:** each program that answers a point is asked together, and the first in the
  person's order to answer other than `default` in time is used. One still to answer as the time
  runs out is passed over for the next that has; with none in time, the first answer to come goes,
  late.
- **Three late answers in a row** take the point from the session: it hears
  `hooks.off {point, why}`, whether subscribed or not, and the next program in order answers, or
  the viewer. `hooks.set` again takes it back. An answer not come in 2 seconds is not waited for.

A program that doesn't answer a point it registered (`-32601`), or fails (any error), passes it on
as `default` does. The JavaScript client answers with `viewer.handle("hook.hover", handler)`, the
Python client with `viewer.handle("hook.hover", handler)`; a handler returns the answer.

**One owner a point, in the person's order.** `~/.geometryview/extensions.json` keeps the order of
programs, by name, as `{"order": ["linter", "sim"]}`; a program goes last the first time it
registers a hook. The first in the order that registers a point comes first (`"owner"` in
`hooks.set`'s answer); the rest wait (`"waiting"`), though each is asked at the same time. One that
answers `default` passes to the next, and the last to the viewer. The order, not which program
started first or answered first, decides.

**The person sees it and changes it** in the Programs view: each program that answers hook points
says which, and after whom (`Answers card first; hover after sim`), with **Ask first** to put it
first in their order. A point taken for answering late is said there too, until `hooks.set` takes
it back.

**Nothing is asked for nothing:** with no program registered, the viewer asks nothing and does
what it does. Pictures never ask: they show what the viewer does.

**No context menu yet:** the viewer has none to hook. A program's commands, keys and toolbar
buttons do what a menu item would.

## Toolbar buttons

A command declared with `toolbar`, one of the viewer's icons, has a button in the toolbar: the
icon, with the command's title as its tip. Pressed, it tells the program as the command's key
does, with a `command` event, `{"command": "next"}`.

```json
{ "jsonrpc": "2.0", "id": 5, "method": "commands.set", "params": { "commands": [
  { "id": "next", "title": "Next finding", "key": "n", "toolbar": "alert" } ] } }
→ { "shown": true, "commands": [{ "id": "next", "key": "n", "toolbar": "alert" }], "problems": [] }
```

- **The icons** are the viewer's own, so a program's buttons look as its tools do. The welcome
  lists them, as `toolbar.icons`: `alert`, `check`, `search`, `layer`, `eye` and others. An icon
  not among them gives the command no button, and says so in `problems`.
- **Where:** every program's buttons are a group of their own, after the viewer's tools and before
  More, in the order programs declared them.
- **Room:** the toolbar has 8 buttons for every program's (`toolbar.most`); a command past them has
  none, and says so in `problems`. A narrow window folds programs' buttons into More first, before
  any of the viewer's tools; there, each is a row with its icon and title.
- **Gone** with the program, or when it declares its commands again without them.

## HTML panels

A program may show a page of its own, in its own style: a card beside the view, or a sheet over it.
`html.show` shows the page in place of this session's panel `id`; `html.hide {id}` takes it away,
and `html.hide {}` all of this session's; `html.post {id, message}` sends its page a message.

```json
{ "id": "controls", "title": "Heat in the base plate", "height": 232,
  "html": "<style>button { font: inherit; }</style><button id=\"play\">Play</button><script>…</script>" }
→ { "shown": true }
```

| Field | What | Default |
|---|---|---|
| `id` | 1 to 64 letters, digits and `. _ : -` | (needed) |
| `title` | Up to 120 characters, over the page; its program's name is under it | The program's name |
| `html` | The page, as text: 2 MB at most, its scripts, styles and pictures in it | (needed) |
| `where` | `side`: a card in a column on the right, above the selection card; `sheet`: a card over the view, which is faint behind it | `side` |
| `height` | The page's, in points: 80 to 1,000 beside the view, 160 to 1,000 in a sheet; less if the window is | 240, or 420 in a sheet |
| `width` | A sheet's, in points: 280 to 1,200 | 560 |

`shown` is false while no viewer is connected: the panel shows once one is, and again when a page
is reloaded. The viewer draws the card, its title and the program's name, and Close: the page is in
the card, so it can't pass for the viewer's own.

**What the page may do:**
- **Run its scripts,** and show its styles, pictures, fonts and sound, written in it or from `data:`
  and `blob:` URLs; WebAssembly too.
- **Talk to its program:** `geometryView.post(message)` sends it `html.message {id, message}`, and
  what the program posts comes to `geometryView.onmessage = (message) => …` (or
  `geometryView.addEventListener("message", …)`). A message is JSON, 1 MB at most each way. What
  the page posts before it has loaded comes once it has.
- **Look as the viewer does,** if it likes. The viewer's colours, type and sizes are CSS variables,
  and its font, Plex Mono, is loaded; the page's text is in them unless it says otherwise.
  `geometryView.theme.variables` has them too.

| Variable | What | Variable | What |
|---|---|---|---|
| `--gv-paper` | Behind the view | `--gv-accent` | The accent, a blue |
| `--gv-sheet` | A card's sheet | `--gv-accent-wash` | The accent, pale |
| `--gv-sheet-sunk` | A sheet set back | `--gv-caution` | A caution's yellow |
| `--gv-ink`, `--gv-ink-soft` | Text and lines | `--gv-critical-wash` | A critical's red, pale |
| `--gv-muted`, `--gv-faint` | Quieter text | `--gv-font` | The type: Plex Mono, then the system's monospace |
| `--gv-rule` | A rule between rows | `--gv-text-xs` … `--gv-text-l` | 10.5, 11.5, 12.5 and 13.5 px |
| `--gv-highlight` | A row hovered | `--gv-line`, `--gv-radius` | A line's width; a control's corner |

**What it may not do,** on every surface: reach the network, by any way (`fetch`, a picture, a
style, a font, a frame, a form, a window it opens, a name looked up ahead, or by going to another
address); reach the viewer's page or storage, or its program's; or keep anything. Its page has an
origin of its own, opaque. What it needs from the network, its program fetches, within its manifest's origins, and
posts it. Keys typed in it are its own: the viewer's shortcuts don't hear them.

**The person closes a panel** with its Close: the program hears `html.closed {id}`, and may show it
again, from a command say. `html.message` and `html.closed` come whether subscribed to or not.

**Panels are chrome:** they are not in pictures, and nothing anchored to the model is drawn in them.
They go with their session.

**Where it runs:** on the page and the iPhone, in a frame in the page; in the Mac app, in a web view
of the card's own, holding the same frame. A message to the page and back takes about 2 ms there.

**Limits:** 4 panels a session; a page of 2 MB; a message of 1 MB. Past them, `-32002`.

An example: [a simulation viewer](examples/extensions/simulation/), a package run inside the
viewer whose controls are a panel, its page named in its manifest.

## Extensions inside the viewer

An extension may run inside the viewer instead of beside it: one ES module, in a sandbox of its
own, on every surface (the browser, the hosted site, the iPhone and the Mac app). It speaks this
protocol as a program outside does, to the same viewer: its commands, panels, drawings,
appearances and hooks are a program's, in the same order.

```js
// The module: one file, which exports activate(viewer).
export async function activate(viewer) {
  await viewer.request("commands.set", { commands: [{ id: "next", title: "Next finding", toolbar: "alert" }] });
  viewer.on("command", ({ command }) => { /* … */ });
  viewer.handle("hook.hover", ({ under }) => ({ show: [] }));
}
```

**`viewer`** is the client a program gets from the JavaScript library's `connect()`: `welcome`,
`request`, `on`, `off`, `subscribe`, `handle`, `close` and `onclose`. The viewer said `hello` for
it; `welcome.inside` says what it is: `{"id", "permissions": {"network": [origins]}}`.

**Its sandbox:**
- **A frame with an origin of its own** (an opaque one), and a Worker in it: none of the page's
  storage, where the person's models and library are, and none of its document.
- **No network but what its manifest lists:** `fetch` is the viewer's, to those origins alone
  (https, or http on this computer), never the viewer's own, and none on this computer or its
  network unless the person added its package from a folder of their own (or started it by hand,
  as `geometryViewExtensions.start` does), without the person's cookies, following no redirect:
  `GET`, `HEAD`, `POST`, `PUT`, `PATCH` and `DELETE`, no header a browser keeps for itself, 64 MB
  each way. Nothing else reaches the network: no WebSocket, no WebRTC, no
  script from elsewhere. What it fetches it may run, as WebAssembly or a module of its own making:
  its permissions say where its code may come from.
- **No `eval`, and no Worker of its own:** `Function` from text is refused, and `Worker` is not
  there, so all it runs is watched (below).
- **WebAssembly** runs; its bytes come from the module or through `fetch`. The module is one file:
  it has no folder to import others from.
- **What a program outside may and it may not:** `open` a file by its path, and `commands.list`
  and `commands.run`, which are the AI app's: `-32005`. `describe` and the `model` event give it
  the files' names, not their paths.
- **Its hooks' answers have less time:** 4 ms for hover, 16 ms for a click and the card;
  `welcome.hooks.budgetMs` says so. Three late in a row take the point, as a program's do, but
  what counts is its own time, from hearing the question to answering it, which its library adds
  to each answer: not the viewer's wait on either side, as on an iPhone, where a hover's question
  can wait 5–13 ms while the viewer draws a frame. With no socket between, an answer takes well
  under a millisecond there and back while nothing draws.
- **Busy for 5 seconds on end, it is stopped,** and the person told: five pings a second apart
  went unanswered. Its session ends, and with it what it showed. A ping late in going, as when the
  computer is too busy to run the page, starts the count again: the extension is not stopped for
  the viewer's own wait.
- **Safe mode,** `?safe` on the page, runs none.

**Limits:** a module of 8 MB; a message of 16 MB; 64 origins; an answer to `fetch` of 64 MB.

**In the Mac app,** the page's host runs in a web view no one sees, so an extension finds there
what it finds on the page: the same frame, Worker, library and limits. WebKit runs it in processes
of its own, made with the first extension, about 60 MB in all; the first starts in about 0.3 s.
- **`fetch` goes through the app's network service,** which checks the origin again. No CORS
  header is asked for there, as it is of a server the page reaches; one that answers the page
  answers the Mac too.
- **Its hub is the viewer's,** as on the page: the app's own while it has joined no launcher, the
  launcher's once it has. Each extension is started again as the app joins or leaves, its session
  the new hub's, and what it showed with the old one gone.
- **Through the launcher, its answers come as a program's do,** through the app's network service
  and the launcher's socket, and have a program's time: `welcome.hooks.budgetMs` says 50 ms for
  hover. On the app's own hub, hover's answer takes about 2 ms there and back (90% within 6 ms),
  and the extension's part of it about 1 ms.

**A package's module** is run by the newest viewer, the page or the Mac app, as the launcher tells
it ([packages.md](packages.md), "Inside the viewer"). For development without one, the page's
console runs an extension: `geometryViewExtensions.start({id, name, version, module, permissions:
{network}})`, with `module` its text; `stop(id)` and `list()`.

## Versions

As version 1's: additions raise the minor version (`2.0`, `2.1`, …). A viewer speaks version 1
beside version 2, and the handshake picks.
- **2.4** (GeometryView 0.15) added to 2.3: `style`, `projection` and `focus` in `describe` and
  `open`'s answer, as version 1.3 has them; `host` each time the viewer requests go to changes, not
  only when what is offered did, the report's `host.connected`, and `model` as the viewer changes;
  and what a viewer is shown kept, set and cleared, with no viewer connected.
- **2.3** (GeometryView 0.14) added to 2.2: a dimension's `side`, its arrows outside when its
  span is short, and its value on the line's far side from its points; a line's `arrows`; an
  appearance's `quiet`, listed in the welcome's `appearance.parts`; hover's
  `{"show", "default": true}`; a session's `section` shown as its own, the person's kept; the
  capability report as the viewer's, so a Mac app older than the launcher is offered only what it
  does, with `-32005` for the rest; and the `host` event as the viewer changes.
- **2.2** (GeometryView 0.13) added to 2.1: a mesh's `cap`, `outline` and `edges`, listed in
  the welcome's `drawing.mesh`; the `dimension` item, in `drawing.items`; a line's `offset`;
  `hooks.set`'s `scope`, `targets` and `faces`, listed in `hooks.scopes`, and the Annotations
  list's hover asked as hover; `lit` in a colour; `draw.focus` and `draw.hover`; `views.set`,
  `views.clear`, `camera.back` and `camera.frame`'s `turn`, the welcome's `views` and
  `drawing.focusMeshes`; and the `pointer` and `key` events.
- **2.1** (GeometryView 0.12) added to 2.0 (0.11): `files.read`, an open file's bytes, offered to
  the person's own programs and to packages whose manifest asks for `permissions.files: ["open"]`;
  and what version 1.2 added.
