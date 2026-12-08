# ADR 0023: Extensions, version 2: capabilities, hooks, two runtimes, the kit and catalogues

Status: **accepted** (2026-12-06), with the person's answers to its six questions (the last
section). It replaces ADR 0020's decisions 3 ("what, never how"), 12, 13 and 14, and moves ADR
0022's features into the kit (decision 6). Built in 0.11 as far as the milestones say: the
reference is [protocol-2.md](../api/protocol-2.md), [packages.md](../api/packages.md),
[catalogues.md](../api/catalogues.md) and their schemas, and what isn't built yet is listed after
the milestones, with the shapes it was outlined in.

## Context

ADR 0020 let extensions in on one rule: **an extension says what, GeometryView decides how.** A
layer names parts, tones and shapes; GeometryView chooses colours, line patterns, label places, what
hover does and how a focus shows the rest. That kept every surface alike and every picture testable,
and it worked for the first extension, a geometry linter.

It also meant that **every behaviour an extension needed became a feature of the core.** Each brief
from the linter's project asked for one more:
- 0.9: places to look, a pin at every placement;
- 0.10: disclosure, hover previews, facts, groups, the list's search, detail views (ADR 0022);
- briefs 06 to 08: place-specific shapes, a "light" hover, phantom meshes, dimension stand-offs.

Each was general enough to defend, and each was one program's idea of how a review should look,
fixed into GeometryView for everyone. The core was growing a review tool's policy.

**The direction now** (the person's decisions, 2026-12-06):
- **Extensions should be able to change the viewer to the person's taste and need:** show a
  simulation, drive a linter's review, recolour, re-light, add views and panels. GeometryView does
  not impose how things look or work.
- **Capabilities plus an optional kit.** The core offers general capabilities, and widens them. What
  it does today for annotation layers becomes a bundled kit that an extension may use, override or
  ignore. Nothing is taken away from layers written for 0.10.
- **Code runs inside and outside the viewer, through one API:** programs on the person's computer,
  as now, and sandboxed code inside the viewer, on every surface.
- **Anything through the API:** explicit colours, opacity, line styles and colour maps; an
  extension's own HTML panels; hooks that replace what hover, a click, the card and the toolbar do.
  With nothing given, the person's style holds.
- **Installing is as easy as in VS Code or Claude Code:** an Extensions page to search, add, update
  and remove, from catalogues anyone can publish.

**What stays from ADR 0020,** because the direction doesn't touch it:
- **Speed:** nothing costs anything while no extension is enabled.
- **Security:** local only, a token per run, the Mac app's sandbox, and no network for what parses
  a file (network only in its service, until X5 gave the app the network for WebKit and the helpers
  a service of their own, offline).
- **The engine draws everything in the 3D view,** in the main pass, on Metal and WebGPU alike.
- **The same pixels for the same input,** so golden frames can test it.
- **Addressing** by the file's own ids (decision 4), and the protocol's shape (decision 10).

## Decisions

### 1. The rule: GeometryView gives capabilities; extensions decide policy

**The core keeps only what one of these holds for:**
- **every extension would need it,** whatever its domain: naming parts, the camera, the section,
  events, pictures;
- **only the engine can do it:** drawing in the 3D view, picking, depth, laying text out against the
  model so it never lags the camera.

**Everything else is an extension's,** the bundled kit's included. A request from an extension is a
test of the capabilities: if the capabilities can't build it, they widen; the request itself does
not become a feature.

**With nothing given, GeometryView looks as it does.** An extension that gives a colour gets that
colour; one that gives a tone gets the style's. Defaults are the person's style and the kit.

### 2. One API, `geometryview.api/2`

Both runtimes speak it, as JSON-RPC 2.0 as now: over the launcher's WebSocket from outside, over
`postMessage` from inside. Version 1 stays (decision 11). The capability report says which groups a
viewer offers; a viewer may offer fewer on a surface (the iPhone runs no programs, for instance).

| Group | What it gives | New in 2 |
|---|---|---|
| **Scene** | `describe`, `structure`, addresses; geometry queries: a node's box, faces, a face's area and normal, a point on the model under a pixel, distances | the queries |
| **Appearance** | Per occurrence and per face: colour (sRGB, with alpha), opacity, hidden, lit (as hover lights one), a tone (the style's colour); per-vertex scalars shown through a colour map, with a legend; restore. Always a presentation over the person's state, as ADR 0020 decision 5 has it | all but tones |
| **Drawing** | Lines, polylines, points, meshes, text and images anchored in the model or on the view, each with an explicit look: colour, width in points, pattern (a dash list in points, or a role's), opacity, how it shows where hidden (`hide`, `faint`, `dashed`, `over`), and a depth bias | explicit looks, images, `over` |
| **Text** | The label layout service: pins, labels, leaders and counts kept clear of each other and of the overlay, steady as the view turns. Offered to every extension, imposed on none: an extension may place its own text instead | the service as a call |
| **Views** | `camera.*`, `section`; extra views an extension places on the view (a rectangle, its own camera, a caption), as detail views are today | extra views |
| **Events** | As version 1, plus pointer down, move and up with modifiers, keys, and the frame (at most once a drawn frame, only while asked for) | pointer, keys, frame |
| **Hooks** | What hover lights, what a click selects, the card's content, the context menu, toolbar buttons and keys (decision 3) | all |
| **UI** | Declared commands and panels, as version 1; HTML panels (decision 5) | HTML panels |
| **Pictures** | `picture`, drawing what the engine draws, an extension's drawing included | |
| **Storage** | A small store of an extension's own settings, per person, kept by the viewer | all |

**Explicit looks keep the drawing quality.** A width is in points and a pattern in points, so a line
looks alike at any scale and pixel density; colours are blended in the engine's colour space as the
style's are; text uses the engine's atlas. An extension cannot ask for what the engine doesn't draw
well; it can ask for what it likes.

**Changes are batched by frame.** Appearance and drawing calls between two frames land together in
the next, so a program that recolours 10,000 parts costs one upload, not 10,000.

**Styles from extensions are data.** A package may add styles to the person's list, as VS Code
themes do. A style names a built-in one as its base and overrides its settings: the palettes, the
backdrop, the ink, the studio lights (the tables in `Engine/render/style.h`). It adds no shader code
(decision 10), so it draws as well as the built-in styles, on every surface, in pictures too.

**As built (X7, styles):** [style-1.schema.json](../api/style-1.schema.json); the engine reads one
in `Engine/render/style_data.cpp`, strictly, and draws it in place of its base's (`LookState`
holds it; labels and the overlay take their ink from it). The look card lists a package's styles
in a row after the built-in ones, on the page and the Mac; the look remembers one by
`<package id>/<file>`, drawn in its base while the package is gone. Programs hear it in the `style`
event's `extension`. Not yet: pictures of other views drawn by gcli in the launcher are in the
base, and the iPhone, with no launcher, has no packages until X8.

**As built (X2, drawing):** [protocol-2.md](../api/protocol-2.md) is the reference.
- **The handshake picks version 2** when a client offers it: `hello {protocols: [2, 1]}`. The
  capability report adds `groups` and `drawing`.
- **`draw.set` and `draw.clear`:** lines, points and text, anchored in the model, in a node's
  frame at each of its placements, or on the view. Each has an explicit look or the style's.
  Meshes and images come later in X2 and after it.
- **`annotate::Drawings` reads, keeps and builds them** (`Engine/annotate/drawings.h`), by owner.
  The core merges their marks after the kit's, so the kit's items keep their places.
- **A drawing's items have none of the kit's focus.** They don't step back, and they aren't left out
  while an item is focused. Their hover, pick and click are their owner's: the launcher passes
  `{drawing, item}` to that session alone, and the kit hears nothing of them.
- **Explicit looks reach the shaders through the marks buffer:**
  - **`kMarkOwn` segments** carry their colour, width, hidden look, lift and dot shape. Their dash
    patterns are records at the start of the buffer, made to draw nothing.
  - **Marks on the view** write their pick id in the main pass, and their colour in a pass after the
    outlines, as labels are drawn, so no outline crosses them. That pass runs only while there are
    any.
- **Drawings go with their session,** and with the files they were drawn over, as layers do.
  Pictures of what the person sees include every drawing. Other views, which gcli draws, include
  the asking session's.

**As built (X2, appearance):**
- **`appearance.set {id, items}` and `appearance.clear`,** each item naming targets as layers do
  and giving any of a colour, a tone, an opacity, hidden and lit. An id the extension chooses,
  rather than a handle returned, as drawings have: a time step replaces one appearance in one call.
- **A later setting wins, field by field** (`annotate::Appearances`, `appearances.h`). Each field
  is painted a node at a time, in the order last given, so nesting resolves either way and a node
  named again costs nothing more.
- **Over the kit's presentation, never into the person's state:** the core writes hidden, ghosted
  and lit into the renderer's copy after the kit's tones and focus. The person's selection still
  shows.
- **What reaches the GPU:**
  - **A colour is a palette look of its own,** after the tones', drawn as a file's colour is, in
    Blueprint and Technical too.
  - **An opacity is a copy of the part's look** with the opacity in its first texel's alpha. The
    part is ghosted in the copy, and the see-through pass draws it in its own colour that faint.
  - **Lit is a new state bit,** `kStateLit` for a part and `kFaceLit` in a face's byte. The surface
    shaders tint it as hover does.
- **Faces take a tone, hidden or lit;** a face's colour and opacity wait for a per-face look.

**As built (X2, meshes):**
- **`{kind: "mesh", positions, triangles}`** in a drawing, in the model or a frame's placements,
  never on the view. A mesh is outlined as parts are; its own edges came in 0.13 (below).
- **Packed with the layers' meshes in one request.** `Drawings::build` reads the kit's request back
  and writes it again with the drawings' meshes after it, so the importer packs both into the one
  annotation document the renderer already draws. Drawn again with the same points, nothing is
  packed again; only the looks change.
- **Its own look, none of the kit's focus.** `MarkMesh` carries a drawing's colour and opacity;
  `LookState::setMeshLooks` gives meshes the parts' paint and fainter looks, and the core skips the
  kit's quiet look and context for a drawn mesh. Below an opacity of 1 the mesh is ghosted, so the
  pointer passes through it, as through a fainter part.
- **Hover and pick go to the owner** through the marks' items, as a drawing's strokes do.

**As built (0.13, phantoms):**
- **`cap: false`** opens the mesh as a hidden face opens a part: a state bit, `kStateOpen`, that
  `kStateOpened` takes in, so it draws both sides and has no cap, in both renderers. A look, not
  geometry: drawn again with another cap, nothing is packed again.
- **`edges: {look}`** draws the mesh's creases and border as the drawing's own strokes, with every
  look a line has. They are found once, as the mesh is set (`annotate/mesh_edges.h`): its points
  welded as the importer welds them, a crease where faces meet at 30 degrees or more.
- **Its outline in that look** is found again whenever the eye moves, from the smooth edges whose
  two triangles face either way, joined into lines so a pattern runs on along them. Those strokes
  are a second marks buffer (`Backend::syncOutlines`), so a turning view sends only them, not every
  layer's marks. The GPU's own outline can't be dashed: it is a change of tag between pixels.
- **`outline: false`** gives the mesh's occurrences the quiet tag (`kTagQuiet`, the last of the
  red tags, and `kGhostTagQuiet` of the green). Compositing draws a line at a quiet body's border
  only where the other body is nearer, so a part in front keeps its outline. Ordinary tags now run
  from 1 to 126, and ghosts' from 1 to 62.
- **`edges: false`**, and `edges` with a look, set `kStateNoEdges`, which the edge passes skip.

**As built (0.13, dimensions):**
- **A `dimension` item `{from, to, offset, text}`:** its line, an arrow at each end, an extension
  line from each point, and its value set by the label service from its line, as the kit's
  dimensions' are (`MarkText`, now with its own colour, opacity, size and offset), with no pin.
- **Standing off is the shaders' work:** a stroke carries how it stands off (`kMarkStandMask`) and
  by how many quarter points (`kMarkOffsetShift`) in its flags, and the marks' vertex shader moves
  its two ends on screen square to it, toward the side facing up the screen, as the layout sets the
  value. A turning view sends nothing again. A line's `offset` uses the same bits on each stroke.

**As built (0.13, checking drawings):** `annotate-check --drawings` draws a list of `draw.set`
params, alone or over a layer, through the same pictures (`GeoRenderOptions.drawings`), and the
layout check measures their text with the layer's labels. Fixed text is a hit of its own
(`LabelHit.fixed`): pins whose disc would touch it, and counts, wider, are left out, as by the view
cube, and text put on the view wholly off it is outside. The picture returns the drawings' reports
(`GeoThumbnail.drawing_report`), which now list text with characters the atlas lacks.

**As built (0.14, dimensions and lines):**
- **A dimension's `side`** is a direction in the model, the one it stands off to, so it no longer
  flips as the view turns; without one, the side facing up the screen, as before.
- **A short span** puts its arrows outside, pointing in, and its value beside; with a negative
  `offset`, the value sits on the line's far side from the part.
- **A line's `arrows`** puts arrowheads at its `start`, `end` or `both`.
- **The drawings check** finds arrows that cross, values over the part or between the line and
  the part, and text over lines.

**As built (X2, fields):**
- **Fields are on drawn meshes, not on the model's parts.** A part's packed vertices are welded,
  split at creases, reordered and copied between meshlets, and a refinement replaces them, so
  "vertex k of part P" can't be named stably. A field over a part is drawn as the part's own mesh,
  with the part hidden by an appearance: the route the deformed shapes already take. A program
  has that mesh from its own solver, or, once the geometry queries are built, from `scene.mesh`
  (below). The table's "per-vertex scalars" in Appearance is met this way.
- **Values are a mesh's points', mapped to packed vertices by the importer.** Packing a request
  records each packed vertex's point (`SectionKind::VertexSources`, which older readers skip), and
  the core gathers the values there, scaled to the range. A new time step with the same points
  is not packed again: only the values reach the GPU.
- **On the GPU, through the palette.** A field mesh's occurrence carries `kStateField`; its look's
  second texel is where its values start in the palette and its third where its map's 256 colours
  do, both after every look. The mesh or vertex stage reads its vertex's value, and the fragment
  stage blends the map's colours, shaded by the style. Neither renderer gains a binding; WebGPU's
  palette becomes visible to the vertex stage.
- **Maps:** viridis, inferno, coolwarm and grey, or 2 to 64 stops. turbo is left out: its table is
  Apache-licensed, and a program can give its stops.
- **A time step (X2's measure):** on the page, a 90,000-point sheet's step took 464 ms through
  the launcher, its values alone 109 ms. Two changes made those 246 ms and 16 ms:
  - **Meshes kept by id:** a mesh drawn again by its id alone keeps its last version's points and
    triangles, so a step sends its values alone. The launcher's copy, for the Mac's pictures,
    takes them too.
  - **Numbers read without strtod where it is exact** (Clinger's fast path): WebAssembly's strtod
    was some twenty times slower than the native engine's whole read.
  A new shape is packed again (76 ms natively, about 190 ms in WebAssembly, for 179,000
  triangles), and the last stays drawn until it is. `scene.mesh` is left to the geometry queries:
  on the page a part's vertices are only on the GPU, and reading them back needs the file's cache,
  which those queries need too.
- **The legend is a drawing item,** `kind: "legend"`, built in `Drawings::build` from strokes and
  text on the view: 128 abutting strokes of the map's colours, an outline, ticks and values. It
  needs nothing new from the renderers, and it reads as drawn in the style, wobble included.

**Planned (X10, the geometry queries; 2026-12-06, after X9):** the Scene row's queries, which no
milestone had taken. The survey behind it: on the Mac every cached byte is a mapping the CPU can
read; on the page a body's vertices and triangles go to the GPU alone, its meshlets and face records
stay in memory, and the kept cache file can be read again by range, as triangle mode reads a
triangle's number. Nothing records a face's surface kind, area or normal; a pick has a point and no
normal; there is no spatial index on the CPU.
- **The methods,** in the Scene group, answered by every `api/2` hub, inside and out:

  | Method | Params | Result |
  |---|---|---|
  | `scene.box` | `{document?, nodes}` | `{boxes: [{node, min, max, exact}]}`: each node's box as drawn, from its bodies' points. Past the budget, the box of its bodies' boxes, `exact: false`. |
  | `scene.faces` | `{document?, node}`, a node that places one body | `{faces: [{face, area, center, normal?, kind?}]}`. `face` as layers name it (`"#id"`, or its number where the file keeps no ids); `area` in the model's units squared; `center` weighted by area; `normal` where the face is flat; `kind` where the file says. |
  | `scene.at` | `{x, y}` in points | As `pick`, with `normal`: the surface's at the point, from the triangle under it. |
  | `scene.distance` | `{a, b}`, two targets as layers name them | `{distance, from, to}`, the nearest points; `0` where they touch or cross. |
  | `scene.mesh` | `{document?, node, encoding?}` | `{positions, triangles, faces, faceIds}`, placed: flat, as `draw.set`'s meshes take them, so a program can colour a part by a field without its own mesh. `faces` gives each triangle's face, an index into `faceIds`. `encoding: "base64"` sends the numbers as little-endian float32 and u32. |
- **One reader of triangles, in the model layer,** shared by the core and `gcli`. It decodes a
  body's points, normals, faces and triangles from its segment's records. On the Mac, and in `gcli`,
  they are read where they are mapped. On the page the core reads the body's ranges of the kept
  cache file through the host's `readBytes`, a few reads a body, and lets them go with the answer.
  Nothing is held between questions, so nothing costs while no one asks.
- **The finest level a surface can read:** the Mac reads a refined body's own triangles; the page,
  whose refinements live on the GPU alone, reads the level its cache keeps. A page with no kept
  cache (no storage, or still importing) answers `-32005`, saying why.
- **Surface kinds are recorded at import,** one byte a face, in a new section of the model segment
  that older readers skip and the page keeps in memory: plane, cylinder, cone, sphere, torus,
  revolution, extrusion, B-spline, offset, other. A cache written before has none, and its answers
  leave `kind` out until the file is imported again; STL files have none.
- **Distance by branch and bound** over the meshlets' bounding spheres, exact triangle to triangle
  within the nearest; no index is built or kept.
- **Budgets:** an answer reads at most 4,000,000 triangles, the drawing room's, and is at most a
  message's 16 MB; past either, `-32002`, naming which.
- **Everywhere at once:** the Mac app and the page (with it the iPhone), inside extensions, `gcli
  measure` for pictures' callers, and an MCP tool, `measure_model`, for AI apps: a part's size, a
  face's area, the distance between two parts.

*Built (X10):* as planned, with these differences.
- **Where the code is.** The reader and the measures are in the model layer (`model/body_mesh`,
  `model/measure`). Reading a query's params and writing its answer is `core/scene_queries`, over a
  `scene::Scene`: the core uses it for programs, adding the page's reads and `scene.at`'s pick, and
  `gcli measure` uses it for its command line.
- **Distance.** A bounding volume hierarchy over each side's triangles, split at the median, four
  triangles a leaf, is built for the question and dropped with it. The nearest pairs of boxes are
  searched first, and exact triangle-to-triangle distances are taken in double. Meshlets' spheres
  were looser than the triangles' own boxes.
- **The page's reads.** A fresh import's segments now carry their place in the cache file kept, as
  a streamed one's did, so a body the GPU alone holds is read back from it.
- **Surface kinds** come from the STEP index when the model is written: the last reference of each
  face is its surface, and a trimmed surface counts as its basis. The names are `plane`,
  `cylinder`, `cone`, `sphere`, `torus`, `revolution`, `extrusion`, `bspline`, `offset` and
  `other`. A file that only OCCT's whole-file reader can read leaves them out, since its worker
  reports no kinds.
- **Numbers** are written as floats, the precision the records hold.
- **`measure_model`** names parts as `get_structure` lists them, or by a path of names where they
  share one. It answers in text: a size, the largest faces, or a distance with its nearest points.

### 3. Hooks replace a default, within limits

A hook point has a default, which the kit or the core gives. An extension that registers for it
replaces the default while it is enabled.

| Hook | Asked with | Answers | Default |
|---|---|---|---|
| `hover` | what is under the pointer: a part, a face, an item, a mark | what to light, and how: occurrences or faces, a colour and opacity, or `default` | the core's hover; the kit's preview for an item |
| `click` | as `hover`, with modifiers | what to select, or `default`, or `none` | the core's selection; the kit's focus for an item |
| `card` | the selection or the focused item | rows (as panels') to show in the detail card | the core's card; the kit's facts |
| `contextMenu` | as `click` | items, each a command | the core's menu |
| `toolbar` | (declared) | buttons, each a command and an icon from the viewer's set | none |
| `keys` | (declared) | keys, each a command, as version 1's commands | none |

**Answers come in time or not at all.** A hook is asked between frames, never on the draw loop.
- **Inside the viewer:** 4 ms for `hover`, 16 ms for the rest. Late, the default is used for this
  event, and the next asks again.
- **From outside:** 50 ms for `hover`, 200 ms for the rest. A program over the WebSocket can't do
  better, and its hover must feel no worse than the default's; past the limit, the default shows
  and is replaced when the answer comes, if the pointer is still there.
- **Three late answers in a row** turn the hook off for the session, and the Extensions page says
  so.

**One owner a hook point, in the person's order.** The Extensions page lists enabled extensions in
an order the person can change; the first that registers for a hook point owns it. A hook may answer
`default` to pass, and the next in order is asked. A new install goes to the end of the order, and
the page shows which extension owns each hook point. The order, not who registered first, decides:
otherwise what hover does would change between launches with which program happened to start first.

**As built (X3, from outside):** [protocol-2.md](../api/protocol-2.md), "Hooks" and "Toolbar
buttons", is the reference.
- **`hover`, `click` and `card`, asked by the engine.** The core asks through an event
  (`GeoEventHookAsk`) and is answered by `geo_engine_answer_hook`; the front ends only carry the
  ask to the launcher and the answer back. The engine holds its default while it waits: hover for
  50 ms, click and card for 200 ms. A late hover or card answer replaces the default if the
  pointer, or the selection and focus, are still the same; a late click's is dropped, since the
  default click was done. A new click flushes a pending one by its default, so clicks never queue.
- **The card's answer is a program's panel,** built by the engine as the Programs view's are and
  laid out in the detail card; its controls are command events with `panel: "card"`.
- **Late, three in a row, the launcher takes the point:** `hooks.off {point, why}` to the session,
  and the next in order answers. An answer not come in 2 s is not waited for.
- **The person's order is a file,** `~/.geometryview/extensions.json` `{"order": [names]}`, by
  program name until X7 gives packages ids. A program goes last the first time it registers a
  hook. Until the Extensions page (X8), the Programs view shows the order: each program says which
  points it answers and after whom, with **Ask first**, and a point taken for lateness.
- **`contextMenu` waits:** the viewer has no context menu to hook. It comes with one, if one comes.
- **`toolbar`:** a command's `toolbar` icon, one of 28 of the viewer's own (those that don't mean
  its navigation), gives it a button, 8 for every program's. Programs' buttons are a group before
  More, folding into More before any of the viewer's tools (`kProgramRank` in toolbar-fold.js, as
  `Toolbar.programRank`).
- **`keys`** are version 1's commands' keys, unchanged.
- **Nothing installed, nothing asked:** with no hook set, the engine takes none of these paths.

**As built (0.13, one's own):**
- **The engine knows each session's scope** (`geo_engine_set_hook_scopes`): its owner, its points,
  `all` or `own`, its targets and whether it is asked by face. It asks hover and a click only over
  what some scope takes in, and names whom (`for`); the hub asks those alone, in the person's
  order. Elsewhere the default is at once, as with no hook. An `own` scope takes in its drawings'
  items by owner, its layers' items by the `c<n>:` prefix their ids carry, and its targets' parts,
  resolved once a scene as occurrence ranges.
- **By body, or by face without the blink:** an `own` scope is asked as the pointer moves between
  bodies. One asked by face keeps the answer shown while the next ask, for another face of the
  same body, waits.
- **The Annotations list's hover is the hook's:** `Core::hoverItem` holds the row and asks it as
  `{layer, item}`; the kit's preview follows only the default.

**As built (0.14, asked together):** the hub asks every program at a hook point at once, and
answers with the first, in the person's order, to answer other than `default`, once those before
it have passed or the viewer's time is up (the engine's 50 and 200 ms, which a test holds the
hub's copy to). The order still decides, as above; asking one after another let a slow
program near the front spend the time of all behind it. A hover's `{show, default: true}` keeps
the viewer's own hover and shows more. A card is asked of a session scoped to its own only about
its own focused item.
- **`lit` in a colour:** up to seven at once, in `FrameUniforms.litColors`, picked by three state
  bits (`kStateLitColorMask`) a surface's vertex carries to its fragment. Seven, since a part's
  state word had three bits to spare; past them, the style's colour. A face takes its part's.

### 4. Two runtimes

**Outside: programs, as now.** Any language, on a desktop, through the launcher. New: the launcher
starts them (decision 7), and they may register hooks.

**Inside: sandboxed JavaScript, and WebAssembly it loads.**

| Surface | Where it runs | Network |
|---|---|---|
| The page, and the iPhone shell (the page in WKWebView) | Per extension, a sandboxed frame with an origin of its own (`sandbox="allow-scripts"`, an opaque origin), its Worker inside it: no DOM of the viewer's, no access to the page's state but through the API | None by itself (`connect-src 'none'`); `fetch` is the host's, which allows only the origins the manifest lists. The iPhone shell is offline: none |
| The Mac app | A hidden WKWebView running the page's extension host, the same frames and Workers (below) | Only through the network service, which checks the manifest's origins |
| `gcli` and the MCP tools' pictures | No extension code runs. What extensions have drawn and coloured is state in the core, and a picture of what the person sees includes it | — |

**Why a frame of its own, and not a plain Worker.** A Worker runs on the origin of the page that
made it, and the page keeps the person's models (the browser's private file storage, `kept.js`) and
library (IndexedDB, `library-store.js`) on that origin: a same-origin Worker could read both. An
opaque origin has no storage of the page's, so an extension keeps its own through the API (Storage,
decision 2). The frame makes its Worker from a `blob:` URL of its own, which shares its opaque
origin; X4 checks this in Chrome, Safari and Firefox. The frame is made only while its extension is
enabled.

**On the Mac: a hidden WKWebView running the page's extension host** (option (b) of the draft), so
every surface runs the same host, and an extension finds the same timers, `fetch`, WebAssembly and
Workers everywhere. WebKit puts it in processes of its own; it needs no network entitlement while it
loads nothing remote, since fetches go to the app's network service. The HTML panels (decision 5)
need WebKit in the Mac app anyway, which has none today.
- **The alternative,** (a) JavaScriptCore in an XPC service of its own, would be smaller, but bare
  JavaScriptCore has no timers, `fetch` or Workers: a second host, with stand-ins that must behave
  as a browser's. Both run extensions out of process, so (a)'s speed is less of an advantage than it
  looks.
- **A spike comes first** (milestone X5): a hover's round trip from the app to an extension and back
  must fit the 4 ms deadline (decision 3), and the start cost and memory are measured (a WebKit
  process, shared by every extension, made only while one is enabled). If the round trip doesn't
  fit, the Mac uses (a).

**As built (X4, the page and the iPhone):** [protocol-2.md](../api/protocol-2.md), "Extensions
inside the viewer", is the reference.
- **The sandbox, as the spike found it:** a frame loaded from its own file
  (`Web/viewer/extension-frame.html`, `sandbox="allow-scripts"`, a CSP of `connect-src 'none'` and
  scripts from `data:` alone), a classic Worker from a `data:` URL running the library
  (`api/inside.js`), and the module from another `data:` URL. Other arrangements fail somewhere: a
  module Worker from a `blob:` URL doesn't start in an opaque origin (Chrome, WebKit); under COEP,
  WebKit starts no Worker in a `srcdoc` frame, nor a `blob:` one, nor imports a `blob:` module.
  Checked in Chrome and in WebKit (a WKWebView on the Mac, `Launcher/test/webkit.test.mjs`), with
  the page's headers cross-origin isolated, as the launcher, the hosted site's service worker and
  the iPhone's loopback server give them, and not, as its `geo:` scheme gives them: an opaque
  origin, IndexedDB and the private file storage refused, no request reaching a server but through
  `fetch` (counted at the server), WebAssembly running. Not checked yet: Firefox (not installed
  here). A Worker can't start Workers of its own in WebKit this way.
- **On the iPhone itself** (2026-12-06, an iPhone 16 Pro, the shell's
  `loopback:viewer:model=ple120-kinds&test=extensions`, offline): the sandbox as above, an HTML
  panel across the bottom of the view, sandboxed and off the network, a busy one stopped in its
  seventh second, and the geometry queries asked from inside, each as `gcli measure` answers it
  (4–134 ms). The first extension starts in 54 ms. Hover's hook didn't keep its point there: its
  ask waited a median 5 ms, and up to 13 ms, on the page's main thread while the frame was drawn,
  since WebKit there runs the frame's messages on that thread. The extension's own part was well
  under a millisecond, and the way there and back with nothing drawing 0.4 ms. Three asks in a
  row went past 4 ms, and the point was taken. So an extension inside is counted by its own time,
  from the moment its library hears the ask to the moment it answers, and not by the viewer's
  wait on either side, as the busy watch already didn't count it.
- **On the hosted site** (0.11.0, 2026-12-07, Chrome): no extension started. GitHub Pages sends
  no isolation headers, so the page's own service worker adds them (`isolation-worker.js`), but no
  service worker sees a sandboxed frame's navigation: the frame came without COEP, and Chrome
  blocked it inside a page that has it. Where the page is isolated by its worker, the frames are
  now made from their pages' text (`srcdoc`, `frames.js`), which takes the page's COEP; the page
  has no CSP, so a frame's policy is still its own, and its origin still opaque. Elsewhere they
  load from their files as before: the Mac app's host pages have a CSP a srcdoc frame would take
  too. `hosted.test.mjs` serves the page as GitHub Pages does and runs the scripted check there.
- **The hosted site has an origin of its own** (2026-12-07): https://geometryview.github.io/,
  deployed by the `geometryview` organization's Pages repository from the latest release. At
  atharvaaalok.github.io/geometryview it shared its origin, and so its storage and service
  workers, with every other page that account's Pages serve. The old address redirects, path,
  query and fragment, and removes the old viewer's service worker; what the browser kept there
  (models, extensions, settings) stays there.
- **The sandbox, not the stand-ins, keeps the network out:** the CSP blocks the frame's and the
  Worker's own requests (without it, the spike's Worker reached another origin); `fetch` is
  replaced by the page's, which checks the manifest's origins, sends no cookies and follows no
  redirect.
- **One hub a viewer.** The sessions code moved from the launcher to `Web/viewer/api/sessions.js`,
  shared: the launcher's `clients.mjs` adds what only it does (tokens, files by path, the Mac app,
  gcli pictures). On a page the launcher opened, an extension's session is the launcher's, over
  `/inside` (the page's token and origin, as `/bridge`); elsewhere, the page runs the hub itself,
  with its handlers as the bridge and the person's order in its storage. Either way, programs and
  extensions share one order, one hook chain, one set of keys.
- **Inside, an extension is not trusted as the person is:** no `open` by path, no `commands.list`
  or `commands.run`, no file's path in `describe` or the `model` event; the page says its hello,
  with its id and permissions.
- **Budgets:** the hook deadlines of decision 3, counted per session: an inside hover's answer
  measured 0.4 to 1.1 ms through the launcher's hub while the page drew (median 0.5 ms), so 4 ms
  holds; the engine still waits as long for any answer as for a program's. A Worker that misses
  the frame's pings for 5 s is stopped, and the person told. It starts no Worker of its own
  (`Worker` is taken away before its module loads), so nothing it runs goes unwatched. Memory is
  not limited: no browser measures a Worker's, so an extension can use as much as its tab may. A message over 16 MB stops it, as the launcher's sockets refuse one.
- **Starting one:** until packages (X7), `geometryViewExtensions.start({…})` from the page's
  console, for development. Safe mode is `?safe`.

**As built (X5, the Mac app):** protocol-2.md, "In the Mac app", is the reference.
- **The spike's answer: WebKit, with the network in the app.** The hidden WKWebView runs the page's
  host as planned, but WebKit won't start in a sandboxed app without
  `com.apple.security.network.client` ("Application does not have permission to communicate with
  network resources", from its networking process): the draft's "it needs no network entitlement
  while it loads nothing remote" was wrong. ADR 0020 kept the app offline because the import
  helpers inherit its sandbox, and a sandboxed process's children can't take one of their own
  (tried: `forbidden-sandbox-reinit`). So, the person's choice (2026-12-06): **the app holds the
  network, and the helpers that parse files are started by an XPC service of their own,
  `GeometryViewHelpers.xpc`, whose sandbox has nothing**; they inherit that. The rule of ADR 0020,
  decision 11, holds where it matters: no process that parses a STEP or STL file can reach the
  network (`--network-probe`, `Launcher/test/app.test.mjs`). The app reads only what the helpers
  make of a file. HTML panels (decision 5) need WebKit in the window, and so the same entitlement.
- **The helper service** (`App/HelperService/main.c`) starts only the helpers in its own bundle, by
  name, with the descriptors the app passes in the message, and kills a connection's helpers when
  it goes. The engine names it `xpc:<service>/<name>` as the importer's path
  (`Engine/ipc/helper_process.h`); gcli and the tests still start the importer as a child.
- **Measured** (the release build, ple120, the pointer swept over it 16 ms a move, a computer
  otherwise busy): the first extension starts in 0.3 s (the web view 0.15–0.25 s); WebKit's three
  processes take about 60 MB. Hover's answer, from the app's ask to its answer back: median about
  2 ms, 90% within 6 ms. Of that, the extension's part, in the page, about 1 ms, and a bare round
  trip between the app and WebKit 0.3 ms (90% within 0.65 ms); the rest is the app's main thread,
  busy as hover changes, which the same bare trip shows too (up to 7 ms). The hub's 4 ms budget is
  counted in the page, so it holds; trimming the main thread's work at a hover change is left.
- **A page no one sees runs late:** WebKit gives a hidden web view's processes a background's
  priority, and on a busy computer the frame's watchdog fell seconds behind and stopped a
  well-behaved extension with the busy one. The web view is a point beneath everything in the
  window, so its processes have the app's priority while the window is seen, and it doesn't
  throttle its timers (`inactiveSchedulingPolicy = .none`). The watchdog, on every surface, now
  counts pings that went on time: a late one starts the count again.
- **One hub a viewer, on the Mac too.** While the app has joined no launcher, the page's hub runs
  in the web view, its bridge the app's handlers (`Programs.swift`). Once joined, each extension is
  started again on the launcher's hub, its session relayed by the app and its network service,
  which gives its hello the launcher's token (the app never has it); a session with the token that
  says it is an extension's is trusted as one. Leaving, they come back to a fresh hub of the
  app's: the network service drops their sessions unsaid as the link goes, and one whose session
  closed under it as a launcher died, its sockets failing together, moves back all the same. Each
  change of hub clears what the last one set, its hooks included: before, hooks a gone launcher
  had set held hover back 50 ms each time.
- **Through the launcher, an extension's answers have a program's time** (50 ms for hover): they
  cross the network service and the launcher's socket both ways; medians of 2 to 7 ms measured,
  the slowest 14 ms. The person's
  order is the launcher's while joined, and the app's own (its settings) while not: the
  Extensions page (X8) makes them one.
- **`fetch` goes through the network service,** which checks the origin again and asks for no
  CORS header, as URLSession doesn't.
- **Not done yet:** no console to start one on the Mac until packages (X7); the app's own checks
  run them (`--extensions-check`).

**One program, either runtime.** The client libraries (Node, Python) and the inside runtime's
library offer the same calls. A program that uses only the API, and the network as its manifest
allows, runs in either; one that reads files or starts processes runs outside.

**Extension code never runs on the draw loop.** The engine draws the state extensions leave, every
frame; extensions change the state between frames.

### 5. HTML panels

An extension may show its own HTML, in its own style, in a panel beside the view or in a sheet.
- **The page:** a sandboxed `<iframe>` (`sandbox="allow-scripts"`, an opaque origin, a CSP of its
  own), talking to its extension over a `MessageChannel`.
- **The Mac app and the iPhone:** a WKWebView with no access to the app's files and no network but
  its extension's permitted origins.
- **The viewer passes its theme** (the style's colours, light or dark, font sizes) as CSS variables,
  so a panel can match it if it likes.
- **Panels are chrome:** they are not in pictures, and nothing anchored to the model is drawn in
  them. What belongs on the model is drawn by the engine (decision 2).

**As built (X6):** [protocol-2.md](../api/protocol-2.md), "HTML panels", is the reference.
- **Two frames, and the outer's policy keeps the inner in.** A panel is a frame sandboxed with
  scripts alone, loaded from the viewer's `extension-panel.html`, whose policy allows no network
  and no frame; the panel's page runs in a `srcdoc` frame it makes, sandboxed again, which
  inherits that policy. A page can always navigate its own frame, and a policy of its own can't
  stop it; its parent's `frame-src` can, since that navigation is the parent's child's. The spike
  showed it both ways in Chrome and WebKit: with `frame-src 'none'`, a page's `location.href` and
  `<meta http-equiv="refresh">` reached nothing; with `frame-src *`, both reached the server.
  `fetch`, pictures, styles, forms and windows reached nothing either way. One frame, its page
  written in with `document.write`, would have left navigation open.
- **No CORS for the type:** the viewer reads its fonts once and hands their bytes to each page,
  which loads them with `FontFace`; a page with no network can't fetch them, and an opaque origin
  couldn't use them if it did.
- **The calls are `html.show`, `html.hide` and `html.post`, by `id`,** as `draw.set` and
  `panels.set` name theirs (the draft had `{panel}`). The page comes as text until packages (X7),
  when a manifest's `inside.panels` may name a file instead. A program outside shows them too: the
  frame is the viewer's, whoever's page is in it.
- **The Mac app** shows each in a web view of the card's own (`HtmlPanels.swift`), whose page
  (`extension-panel-host.html`) makes the same frame with the same `panels.js`. Its navigation
  delegate lets it load nothing but the app's own files and the frames' `srcdoc`, as a second wall.
  Messages cross as JSON text. A message to the page and back, extension to page to extension:
  about 2 ms. Each card's web view is a WebContent process of its own, made as it shows.
- **Where:** a column on the right, above the selection and detail cards, which stand below it;
  on a phone, above the toolbar. A sheet is a card over the view.
- **Not yet:** a page's own file picker (an `<input type="file">` opens nothing in the Mac app
  until its web view answers for one); the person resizing a panel; a dark theme, which the chrome
  doesn't have yet either.

### 6. The kit: today's annotation features, as a bundled extension

**What the kit is:** the annotation layer format (`geometryview.annotations/1`) and everything
GeometryView does with it:

| Moves to the kit | Stays in the core, as a capability the kit uses |
|---|---|
| The focus model and the Annotations list | Addressing and resolving targets |
| Places and stepping (`]` `[` `}` `{`) | Drawing marks and meshes, with explicit looks or tones |
| Disclosure (`show`) | The label layout service |
| The hover preview's look | Hover and click as hook points |
| Facts, groups and the list's search | The card, as a hook point |
| How counts gather; role patterns | Extra views |
| Detail views, as extra views it places | Pictures, `annotate-check` |

**It ships with GeometryView, enabled,** and every layer written for 0.10 shows as it does today. An
extension may switch it off for its own layers, override any of its hook points, or use it and add
its own looks.

**It stays native code,** in `Engine/kit` (until 0.10, part of `Engine/annotate`), for three
reasons:
- **Pictures:** `gcli` and the MCP tools run no extension code. A JavaScript kit would leave every
  picture an AI app takes of an annotated model without its labels and pins.
- **Labels that follow the camera:** the label layout runs again as the view moves (7.4 ms at 50,000
  pins, the median as the view turns, on an M4 Max in release: `labels_test.cpp`'s timing, run with
  `--no-skip`). From a Worker it would trail the camera by a frame or more while the person orbits.
- **The same layout everywhere:** native and WebAssembly layouts agree to the bit, which the layout
  check and `annotate-check` rely on.

**It proves the API anyway, two ways:**
- **It uses only the capability layer and the hook points,** no private way into the core. The
  layer check (`Tools/check_layers.py`) enforces it, so what the kit builds, an extension can.
- **A real JavaScript extension ships beside it,** built only on `api/2`: a simulation viewer (a
  colour map and its legend, time steps, its controls in an HTML panel), as an example in the
  default catalogue.

The kit's interface (the list, its search, the facts) may move to JavaScript later, if the API has
proved itself; nothing here needs it.

**As built (X1):**
- **`Engine/annotate` is the capability layer:** addressing, what drawing is made of
  (`drawing.h`), marks, the appearance over the person's state (`appearance.h`), the label layout
  and its check, the files' facts, and `hooks.h`: `Capabilities`, what the core does for the owner
  of its hook points, and `Hooks`, what it asks of it.
- **`Engine/kit`, between it and the core,** holds the layer format and every decision about it.
  `kit::Kit` owns the hook points live; `kit::Picture` makes the same decisions for pictures,
  where no hook is asked.
- **The core implements `Capabilities` and holds one `Kit`,** forwarding the C API's annotation
  calls to it. The layer check keeps the kit below the core, and lets the modules above it include
  only `kit/kit.h` and `kit/picture.h`. `Tests/unit/kit_test.cpp` drives the kit through a stand-in
  that records only what the capabilities are asked.

**As built (0.13, the kit on `api/2` alone):**
- **Every capability the kit uses is an extension's too.** Detail views became `views.set`; the
  others stepping back while an item is focused, with their meshes quiet, in glass or hidden,
  `draw.focus`; a label shown as hovered, `draw.hover`; a framing that turns about its box,
  `camera.frame`'s `turn`; and going back, `camera.back`, with the view kept by the core where the
  kit kept its own. A session's show while the kit's focus and detail view don't, the last set by
  any session (`Engine/core/core_present.cpp`); one call carries them, `geo_engine_present`.
- **The layer check holds the kit to them:** each method of `Capabilities` (`annotate/hooks.h`)
  says after "api/2:" which methods, events or hook asks do the same, and each must be one the hub
  offers (`sessions.js`). A capability with none fails the check, as does the core calling the kit
  but through `hooks_`: the layers and focus the C API hands on are `Hooks`' methods now.
- **Not yet in `api/2`:** the kit's layer format itself, `annotations-1.md`, which programs give
  through version 1's `layers.set`. Pictures with a view of their own leave sessions' views, focus
  and hover out.

**As built (0.14, presentations):** a session's section is a presentation too
(`present(owner, "section")`): its planes show in place of the person's while the session lives,
the person's own kept and shown again when the session clears it or goes, or at once if they
change theirs. Appearances take `quiet`, the look focus gives the rest of the model, in every
style. The hub keeps what each session shows with a stamp from one counter, and a viewer that
comes later, a page reloaded or the Mac app joining, is shown it in the order it was set,
including what was still on its way to the viewer before; a viewer that joins another hub
clears what the last hub's programs showed, whose session numbers the next hub reuses.

### 7. Packages, programs started from the viewer, and the login item

**A package** is a folder with a manifest (`geometryview-extension.json`, `manifest-1.schema.json`):
- `id` (reverse-DNS), `name`, `publisher`, `version`, `description`, `icon`, `homepage`, `license`;
- `engines.geometryview`, the versions it works with;
- `inside`: the module to run in the viewer, if any;
- `outside`: the program to start, per platform, if any (`command`, `args`);
- `permissions`: network origins, the model's file, files the person picks, the clipboard;
- `contributes`: commands, keys, toolbar buttons, hook points, panels, styles.

**Where they live:** `~/.geometryview/extensions/<id>/<version>/`, with `extensions.json` recording
which are installed, enabled and in what order. The hosted site and the iPhone keep inside-only
packages in the browser's own storage, apart from the person's models and library.

**Local programs without a package:** `geometryview programs add <description.json>`, `list`,
`remove`, as planned for 0.11; a description is a manifest with `outside` alone.

**The launcher starts them:** when the person enables one, or opens a model, as its manifest asks;
with `GEOMETRYVIEW_PROGRAM` naming it, and the token in its environment, so it needn't read
`run.json`. It stops them when the launcher stops.

**The login item:** `geometryview service on|off|status` keeps a launcher running for the person,
as a LaunchAgent on the Mac, so programs and the Mac app find one. Off by default.

**As built (X7):** [packages.md](../api/packages.md) is the reference.
- **The manifest** is checked by one module the launcher and the page share
  (`Web/viewer/api/manifest.js`), as its schema says, strictly: one with any problem is refused
  whole, each problem said. `engines.geometryview` is an npm range. `permissions` is `network`
  alone for now: a program outside runs as the person's programs do, so files and the clipboard
  are asked of no one; they come when the hosted site runs packages (X8). Panels moved into
  `contributes.panels`, each shown by `html.show {id}`. A package of styles alone is a package.
- **Kept** in `~/.geometryview/extensions/<id>/<version>/`, or linked where it is, for developing
  one; `extensions.json` records them. A running launcher watches it, and starts and stops what
  it runs to match, so the CLI needs no launcher and nothing needs restarting.
- **The launcher starts programs** with a token each, which the hub knows them by: their hooks,
  panels, storage and files are their package's whatever name they say. One that crashes 3 times
  in 5 minutes is left stopped, and the list says why. `node` is the launcher's own Node, so a
  JavaScript program needs nothing installed.
- **Inside, one viewer runs packages:** the newest the launcher serves, page or Mac app, told by
  `extensions.run`; the one before is told to run none. Two windows running the same extension
  would answer every hook twice. Styles, data, every viewer lists.
- **Storage** (`storage.get`, `storage.set`) is JSON by key, in `~/.geometryview/storage/<id>.json`,
  for any session with an id: a package's program, or an extension inside through the launcher.
  Removing a package leaves it, and says where.
- **The login item** is a LaunchAgent (`KeepAlive` unless it ends well) or a systemd user unit,
  running `geometryview --service`, which waits while another launcher holds the port. It is
  refused from npx's cache, which npm may clear. Tests write it to a scratch home with a fake
  `launchctl`: turning it on installs it for the person, so they do.

### 8. Catalogues and the Extensions page

**A catalogue** is one JSON file (`catalogue-1.schema.json`) at a URL, usually a GitHub repository's
raw file: a list of entries, each a package's manifest summary, its versions, and per platform a
URL, SHA-256 and size.
- **The default catalogue** is `geometryview-catalogue.json` at the root of this repository, with
  GeometryView's examples and, once it publishes, the linter.
- **The person may add others** by URL. Each is marked "Not checked by GeometryView", on its
  entries too.

**The Extensions page,** in every viewer: search across the catalogues; Installed, with enable,
disable, order, settings, update and uninstall; an entry's page with its description, publisher,
version, permissions and catalogue.

**The hosted site has extensions from the start,** inside-only ones, with the same page, install
sheet and "Not checked by GeometryView" marks as the desktops. It is where people without the app
meet extensions, and its runtime is the first built (milestone X4).

**Installing takes the person's click,** on a sheet that lists the permissions:
- the launcher downloads the package, checks its SHA-256 and size, and unpacks it into the folder,
  refusing links, absolute paths and `..`;
- a package's signature, when it has one, is shown with its publisher;
- nothing runs until the sheet's Install.

**AI apps may propose,** never install: MCP's `search_extensions` finds, `install_extension` shows
the sheet in the viewer and answers once the person chose. `list_programs` and `start_program` cover
programs; a program the person starts themselves starts for an AI app only once they agree, on a
sheet of its own.

**As built (X8):** [catalogues.md](../api/catalogues.md) is the reference.
- **One module reads catalogues and one unzips,** shared by the launcher and the page
  (`Web/viewer/api/catalogue.js`, `api/zip.js`): an entry with a problem is left out, saying why;
  a version whose signature can't be read is left out, not taken as unsigned. The unzip refuses
  links, `..`, absolute paths, `\` and `:`, names that differ only in case, encryption, damage,
  ZIP64 and archives in parts, past 20,000 files or 512 MB.
- **Installing is two steps,** so nothing is kept before the person's click: `prepare` downloads,
  checks size, SHA-256 and the Ed25519 signature (WebCrypto), unpacks into a folder of its own and
  checks the manifest is the entry's id and version, then answers the sheet's facts and a ticket;
  `install` keeps it. The key a package was installed with is kept, and an update signed by
  another, or unsigned, is refused.
- **One page, every surface** (`Web/viewer/extensions-page.js`), its backend the launcher's where
  one is, over the viewer's bridge (`{call}` and `{reply}`, new): a page it opened, and the Mac
  app, which shows the page in a sheet from its bundle and relays its calls, joining the running
  launcher as it opens. Where there is none, the page keeps packages itself
  (`extensions-store.js`), in IndexedDB: inside-only ones and styles, run as the page starts, with
  their storage; a page with none opens nothing.
- **The Mac has no packages of its own:** with no launcher running, its page says how to start
  one. One store a computer, `~/.geometryview`, which the CLI, the MCP tools and every viewer share.
- **A proposal leaves the viewer as it was:** the sheet shows, over the page if it was open, and
  the page closes again after the person's choice if it wasn't; a notice says what was installed.
  With no viewer open, the launcher opens one in the browser to ask in.
- **Packages for the hosted site and the iPhone must be readable from any page** (CORS): GitHub's
  release downloads aren't, so the default catalogue's zips go where its raw files are (X9).

### 9. Performance and safety

- **Zero cost while nothing is enabled:** no frame, Worker or web view, no service, no hook asked,
  no event made, as version 1's events are made only while asked for. The kit costs what layers cost
  today. *As built (0.11.2):* frames cost what 0.10.1's did, but for 0.1 ms on Dawn at 10M
  triangles, the fields' per-vertex value; the page's engine is 16% larger
  ([the measurements](../measurements/extensions/release-0.11.2.md)).
- **Budgets:** a hook's deadlines (decision 3), and an inside extension's CPU (a Worker busy for 5 s
  on end is stopped, and the person told). Its memory was to be 256 MB on desktops and 64 MB on the
  iPhone; no browser measures a Worker's, so it is not limited (decision 4, as built).
- **Safe mode:** holding Shift while opening the viewer, or `?safe` on the page, starts with every
  extension off.
- **What an extension can't do:** read another's state or storage; reach the person's files beyond
  its permissions; run code in the engine; draw outside the API; make a network request its manifest
  doesn't list; change the person's saved settings (its changes are a presentation, gone when it is
  disabled).

### 10. What still stays out

- **Shaders and GPU code from extensions.** The engine draws; extensions say what, and now how it
  looks.
- **Per-frame extension code on the draw loop.**
- **Code fetched without the person's click,** and packages whose checksum doesn't match. One
  exception the sandbox can't close: an inside extension whose manifest lists origins may fetch code
  from them and run it, as WebAssembly or a module of its own making (it may not `eval`). The
  install sheet says so: where its code may reach is where its code may come from.
- **Network access for what parses a file.** The Mac app holds the network for WebKit since X5;
  the helpers that parse STEP and STL files have none, started by an offline service of their own.
- **Domain concepts in the core:** rules, lint levels, simulation units, review workflows.

### 11. Versions and migration

- **`api/1` stays,** spoken beside `api/2`; the handshake picks. Its clients keep working.
- **`geometryview.annotations/1` stays,** read by the kit. A version 2 of the layer format is not
  needed for any of this.
- **The capability report lists groups and hook points,** so an extension uses what a viewer offers.
  *As built (0.14):* it is the viewer's, the one a session's requests go to, by that viewer's
  version, not the launcher's: an older Mac app is offered only what it does, and answers
  `-32005` for the rest. A `host` event gives a session the new report as the viewer changes.

## Worked examples: do the capabilities suffice?

**The linter's four paused asks (briefs 06 to 08),** built as the linter's own code:
- **Place-specific shapes:** the linter draws each place's shapes when its own focus reaches that
  place, through Drawing, and clears them after. No core feature.
- **A "light" hover:** the `hover` hook answers "light these occurrences, in this colour at 30%".
  *Built (0.13):* a hook scoped to the linter's own items and targets, asked by body, the list's
  hover through it, and `lit` in its colour (above, "As built (0.13, one's own)").
- **Phantom meshes (another position of a part):** a mesh with opacity 0.35, dashed edges and
  `hide: faint`, through Drawing. *Built (0.13):* `cap: false`, `edges` with a look of their own,
  and `outline` (below, "As built (0.13, phantoms)").
- **Dimension stand-offs:** lines and text placed by the linter with offsets in points, using the
  label service for the value if it likes. *Built (0.13):* the `dimension` item and a line's
  `offset` (above, "As built (0.13, dimensions)").

**A simulation viewer:** per-vertex scalars on parts through a colour map with a legend
(Appearance); time steps by sending the next field, batched by frame; its controls as an HTML panel.
*Built (X6):* [the simulation viewer](../api/examples/extensions/simulation/), an extension inside the
viewer on `api/2` alone: heat from a torch wandering over a plate under the model, solved as it
plays (a step in half a millisecond), drawn as its own mesh with a fixed range, the values alone
each step; play, step, colour map and a deformed shape in its panel. It found that a drawing's own
text (a legend's values, a text item) showed in pictures but never in the view: the view laid
labels out only for pins and the kit's texts (`Core::syncLabels`, now with a test).
**Deformed shapes are meshes the extension draws** (Drawing), coloured by the field, with the part
itself shown faintly or hidden: the core does not move vertices by a displacement field. Moving them
would touch culling bounds, picking, sections and edges in both renderers, and cost every model. If
replacing a large mesh at each time step proves too slow (X2 measures it), this is looked at again.

**Review pins and measure,** today's examples: unchanged on `api/1`, and on `api/2` with their own
pin looks if they want them.

## Milestones

| | Milestone | Brings |
|---|---|---|
| X0 | This ADR, and its drafts made the reference | Built: the drafts became the reference documents above, and went |
| X1 | The kit split: the annotate code onto a capability layer and hook points, no visible change; the layer check keeps the kit to them | Built; the four capabilities the kit called privately are `api/2`'s in 0.13 |
| X2 | `api/2` Appearance and Drawing with explicit looks; colour maps and a legend; the cost of replacing a large mesh each time step | Built: appearances, drawings of lines, points, text, meshes and legends, colour maps; a drawn mesh's own edges, outline and cap, dimensions and lines that stand off, in 0.13; not images |
| X3 | Hooks, from outside; the person's order | Built: hover, click, card, toolbar; the order in the Programs view; scoped to one's own and the list's hover, in 0.13 |
| X4 | The inside runtime on the page and the iPhone: a frame with an opaque origin per extension, its Worker inside; permissions | Built: the sandbox, one hub a viewer, network origins, budgets, safe mode |
| X5 | The Mac runtime: the spike (a hover's round trip within 4 ms, start cost, memory), then the hidden WKWebView, or JavaScriptCore if it doesn't fit | Built: WebKit, the app with the network and the helpers behind an offline service; both hubs |
| X6 | HTML panels; the simulation viewer example, in JavaScript on `api/2` | Built: panels sandboxed off the network, on every surface; the simulation viewer |
| X7 | Packages, styles as data, programs started from the viewer, the login item | Built: the CLI, the runner, storage, packages inside the newest viewer, styles on the page and the Mac; the login item tested in a scratch home. Not a program's commands before it runs (below) |
| X8 | Catalogues, the Extensions page (the hosted site's included), MCP | Built: the page on every surface, the install sheet, signatures, the browser's own packages, the CLI and MCP |
| X9 | The default catalogue: GeometryView's examples; the linter once it publishes | Built: the examples, made by `Tools/catalogue.mjs` and checked in CI; others' entries when the first publishes (below); in 0.13.1, a repository of its own, [geometryview/catalogue](https://github.com/geometryview/catalogue), and a gallery at geometryview.github.io/extensions |
| X10 | The geometry queries: `scene.box`, `scene.faces`, `scene.at`, `scene.distance`, `scene.mesh`; surface kinds recorded at import; `gcli measure` and MCP's `measure_model` | Built (decision 2, "Built (X10)") |

Each lands on Metal and WebGPU, the Mac app and the page (and with it the iPhone), `gcli` and MCP
together, as ADR 0020's milestones did.

### Not built yet (as of 0.14)

Each is planned in the shape it was outlined in, which may still change when it is built. A
viewer offers none of them, and its capability report lists none.

- **Text, the label layout service as a call:** `labels.layout {pins: [{at, label, tone or
  colour}]}` answers `{id}`, laid out with every other label on the view each frame, as the kit's
  are; `labels.clear {id}`. The kit uses the service; no extension can yet.
- **Extra views:** built in 0.13 as the kit's detail views, `views.set {id, at, size, letter}`
  and `views.clear {id}`, one showing at a time. Not yet: a `rect` or `corner` of its own, a
  camera of its own, a caption, or several at once.
- **Events:** built in 0.13: `pointer {kind, x, y, button, buttons, modifiers, under}`, a move at
  most once a frame, said by the engine (GeoEventPointer) only while a session subscribes; and
  `key {key, modifiers}` for the letters and digits nothing takes, the engine saying those no
  program's command has (GeoEventKey). Not yet: `frame {time}`, and a program taking the pointer
  whole (capture), to drag handles of its own.
- **Hooks:** `hook.contextMenu {under}`, answered `{items: [{command, title}]}` and added to the
  viewer's.
- **Drawing:** images. A drawn mesh's own edges and outline, and one without a cap, came in 0.13.
- **The kit's last private calls (X1):** built in 0.13: `views.set` and `views.clear` (detail
  views), `draw.focus` (the others stepping back, their meshes quiet, in glass or hidden),
  `draw.hover`, and `camera.frame`'s `turn` with `camera.back`. Each of `Capabilities`' methods
  names its `api/2` methods, and the layer check holds it to names the hub offers (below, "As
  built (X1)").
- **A program's commands before it runs (X7):** built in 0.12. A package's manifest commands show
  before its program runs, under the package's name, those with a `when` only while files of its
  kinds are open; pressing one starts the program and gives it the command once it has declared it
  (packages.md). Each program's state, and Start or Stop, show in the Programs view and on the
  Extensions page.
- **The Mac app on its own (X5, X7):** built in 0.12. It joins a running launcher by itself, once a
  file or the Extensions page opens, and one that starts later. With none, its Extensions page keeps
  the app's own packages, those that run inside alone and styles, as a browser keeps a page's
  (`extensions-store.js`, in the extensions' web store), and they run while no launcher's do.
- **The person's hook order (X3):** built in 0.12: one store for each store of packages, the
  launcher's `extensions.json` where one keeps them, else the web store's beside the packages (the
  page's, the iPhone's, the Mac app's own). The Mac app's settings no longer keep one; the order
  they kept is where its store's starts.
- **Others' catalogue entries (X9):** built in 0.12, in `catalogue/listed.json`; in 0.13.1 the
  catalogue moved to a repository of its own, [geometryview/catalogue](https://github.com/geometryview/catalogue),
  one file for each extension, each pull request's entry read as viewers read it and its package
  checked as an install would, with GeometryView's own checks from its npm package. Its old address
  is kept a copy of it for older viewers, and what was installed from there counts as from it. The
  hosted site shows it all at `/extensions/`. None but the examples is listed yet.
- **Memory budgets:** no browser measures a Worker's memory, so it is not limited (decision 9).
- **Reserved manifest fields:** `icon`, `readme`, `engines.api` and `contributes.settings` are
  checked when a package is installed (an `icon` or `readme` must be a file of the package) but not
  yet used: no page shows the icon, the readme or the settings.

## The questions, settled (the person, 2026-12-06)

1. **The kit stays native,** on the capability layer, and a JavaScript example proves the API
   (decision 6).
2. **The Mac runs extensions in a hidden WKWebView,** after a spike on a hover's round trip; if it
   doesn't fit 4 ms, JavaScriptCore in a service of its own (decision 4).
3. **The hosted site has extensions from the start,** with the desktops' page, sheet and marks
   (decision 8).
4. **Styles may come from extensions, as data** over a built-in style, no shader code (decision 2).
5. **Deformation is left to meshes** an extension draws; the core moves no vertices (worked
   examples).
6. **Hooks go in the person's order,** new installs last (decision 3).

**Found while settling them:** a plain Worker on the page could read the person's models and
library, which live on the page's origin; each extension runs in a frame with an origin of its own
(decision 4).

## Consequences

- **Extensions can make GeometryView theirs,** within the sandbox, on every surface.
- **The core stops growing a review tool's policy.** ADR 0022's features stay, in the kit.
- **More to test:** explicit looks across styles, hooks' deadlines, two runtimes, installs. Each
  milestone adds its goldens and end-to-end tests, as ADR 0020's did.
- **More to keep safe:** a code sandbox and a download path. Both get their own review before they
  ship, and safe mode is there from the first.
- **WebKit in the Mac app,** for HTML panels and the extension host, made only while an extension
  needs it.
