# ADR 0020: Extensions: annotations, clients, and what stays out

Status: accepted (2026-12-04), and partly replaced by [ADR 0023](0023-extensions-v2.md) (2026-12-06):
its decisions 3 ("the document says what, never how"), 12, 13 and 14 are 0023's now; the rest
stand. E0 of the extensions plan. The reference is in `Docs/api/`.

## Context

Others want to build on GeometryView without forking it:
- a geometry linter first;
- then simulation results, design review, manufacturing and measurement;
- and AI agents that mark what they are talking about.

They need four things:
- things drawn on the model;
- panels and commands;
- programs that drive the viewer;
- in time, new file formats.

**GeometryView gains no domain features, only the general means to build them.** It keeps five
properties:
- **Speed:** nothing costs anything while no extension is loaded.
- **Security:** local only, a token per run, the Mac app's sandbox.
- **One look** in the browser, the iPhone shell, the Mac app, `gcli` and the MCP tools' pictures.
- **Drawing quality** in every style.
- **The same pixels for the same input,** so golden frames can test it.

A brief from the linter's project proposed three ways in:
- data overlays;
- outside clients over a public bridge;
- sandboxed code in the page.

It came with a prototype: GeometryView 0.6.1 changed over about a hundred commits to show the
linter's findings. Read as evidence of need, the prototype shows what a demanding extension wants.
It also shows what goes wrong when the work lives in one front end:
- **Most of it was page code.** About 7,100 lines; 61% page JavaScript drawing into SVG and a
  canvas. The Mac app, `gcli` and Metal got none of it.
- **Parts were matched by their world boxes,** which can't tell coincident copies apart.
- **Its "everything else" state used the person's own** ghost, undo, look and section, and restored
  them by bookkeeping.
- **Hidden lines read depth back to JavaScript** after every move.
- **Label layout took 10–14 ms a draw for 500 items,** rebuilt every frame. Its jitter was reduced,
  not removed.
- **The style colours were copied into JavaScript.**
- **Linter ideas leaked into its format:** rules, fixes, evidence.

## Decisions

**1. Two ways in, one surface.**
- **An annotation layer is data:** what to show on a model, never how to draw it.
- **A client is a program on this computer** that drives a viewer over the GeometryView protocol,
  `geometryview.api/1`.
- **AI apps** reach a curated part of the same surface through the MCP tools.
- **The surface is defined once,** in `Docs/api/`, with JSON Schemas that the tests validate the
  examples against:
  - the layer document (`geometryview.annotations/1`);
  - the protocol's methods and events;
  - the capability report a viewer gives a client.
- **Code in the page is not in version 1** (decision 13). Clients already give behaviour, out of
  process.
- **Names:**
  - *extension* is the umbrella word;
  - an *annotation layer* is the document, and its things are *items*;
  - a *client* is an outside program;
  - there are no "plugins";
  - "overlay" stays the name of the view aids (ADR 0008).

**2. Layers are read, resolved and laid out in the core, so every surface shows them alike.**
- **A new portable layer, `Engine/annotate/`,** sits after `render` and before `core` in
  `Tools/check_layers.py`. It does three things:
  - it reads a document within limits;
  - it resolves the document's targets, with a report;
  - for a camera, it turns the layer into emphasis, a list of marks and a layout of labels.
- **It is built with `-ffp-contract=off`,** so the native and WebAssembly layouts agree to the bit.
- **The core holds the layers, which of them show, and the focus.**
- **The Mac app, `gcli` and the page hand documents to the engine,** through the C API and wasm.
  None of them interprets one.
- **The engine draws whatever is anchored to the model;** the front ends paint only chrome. Text
  painted by AppKit or the DOM would lag the camera and be missing from `gcli`'s pictures and the
  page's, which is why ADR 0008 put the view aids in Metal.

**3. The document says what, never how.**
*Replaced by ADR 0023, decisions 1 and 2: an extension may say how, with explicit looks. Layers still say what.*
- **Top level:**
  - `schema`, `id` and `title`;
  - `model`: `name`, and optionally `bytes` and `hash`, the XXH3-128 of the file that the cache
    already keeps (`Header.sourceHash`);
  - `items`.
- **An item:**
  - `id`, `title`, `label` (short) and `body` (plain text);
  - `tone`;
  - `emphasis`, pairs of a target and a tone;
  - `shapes`;
  - `view`: a box to frame, a direction to look from, section planes;
  - `reveal`.
- **Tones are general emphasis levels:** critical, caution, accent, note, partner, reference. A
  layer never gives a colour: each style keeps a table of tones.
- **Shapes:** point, polyline, circle, axis, box, mesh, dimension.
  - Each has a role (feature, limit, measure or result), which picks its line pattern as a drawing
    would.
  - Coordinates are millimetres in the file's frame.
  - A shape given in a part's frame is drawn at every placement of that part.
- **What a version 1 viewer doesn't know, it skips and reports:**
  - unknown fields are ignored;
  - unknown shape and target kinds are skipped and reported.
- **Limits:**

  | What | At most |
  |---|---|
  | A document | 16 MB |
  | Nesting | 32 levels |
  | Items | 100,000 |
  | Shape vertices, all shapes together | 1,000,000 |
  | Labels | 10,000 |
  | A label | 256 characters |
  | A body | 4,096 characters |

- **A layer made for another version of the file** (another name, size or hash) is shown, with a
  warning. It is not refused.

**4. Addressing names what the file names, and a miss is reported, never guessed.**
- **An occurrence is the path of source ids from its root.** Each step is the id of the entity that
  placed it:
  - in STEP, an assembly usage or a mapped item;
  - for a body, its solid;
  - for a root, its product definition.
- **Names, with an instance number among same-named siblings, are the fallback,** used only when a
  target is given by name.
- **A part** (a definition) names every placement of it at once.
- **A face** is an occurrence or a part, together with the face's id in the file.
- **How the ids are kept:**
  - Occurrence ids go in the spare words of `NodeRecord` and `OccurrenceRecord`, in cache format 6.
  - Face ids are kept for each placed body. Byte-identical bodies share one definition
    (`Import/step/definitions.h`), and its face records carry the first body's ids.
    - A body merged into another's definition usually has the first body's face ids, shifted by the
      difference of the two solids' ids, because the file copied its records. The importer checks
      this for every merged body.
    - A body for which the shift does not hold gets a table of its own ids (measured in E1: no file
      needed one, `Docs/measurements/extensions/e1.md`).
  - Face records are read only when a layer names faces: mapped natively, and read again from the
    stored cache file in the browser.
- **Every target resolves, or the report says why:**
  - `missing`, with the step where it failed;
  - `ambiguous`, with the count;
  - `stale`;
  - `unsupported`: face ids from an STL file, or from a STEP file read whole by the fallback, which
    keeps no ids.
- **Nothing unresolved is toned.**
- **Triangle ranges are reserved:** an STL file's triangles are welded, grouped and re-sorted on
  import. An extension that knows its triangles can draw them as a mesh.

**Settled in building it (2026-12-04, after E2.4):**
- **In the page, a layer that names faces reports once they are read.** The page keeps face
  records only on the GPU. The engine asks the page to stream the file's cache file again: the file
  or URL it opened from, or for an import the cache file the library kept. The engine copies out
  the records of the bodies the layer names, one segment at a time.
- **Each layer asks once.** A file whose header names another source file, or that can't be read,
  leaves the faces unread, and the layer reports them so. Records read once serve later layers.

**5. Emphasis is a presentation over the person's state, never written into it.**
- **A layer's emphasis lives in arrays of its own:**
  - a tone per occurrence;
  - a page of face tones for an occurrence that has any, two-level as in ADR 0007;
  - the focused item's named set.
- **The GPU sees a composed view, built only while something is shown:**
  - **Tones on parts, and the quiet context:** looks replaced in `LookState::apply`, from the
    style's tone table. The shaders don't change.
  - **Tones on faces:** three bits of a composed copy of the face pages. `faceFlags()` masks the
    face byte to its state bits. A pipeline variant (Metal function constant 11, a WebGPU override)
    takes the tone's look. Faces never share vertices, so the change is exact.
  - **The glass and hidden contexts:** the ghost and hidden bits of composed occurrence words.
  - **Named parts the person hid** show for the focus, unless the item says `reveal: false`.
- **What wins, from first to last:**
  - the person's hide, then reveal, then the context;
  - selection over tone, and tone over look;
  - hover and the hide tool's tint over everything, as today.
- **The person's own state is never touched:**
  - undo, Show All, isolate, the look and the section work on it exactly as now;
  - leaving the focus drops the presentation, so there is nothing to restore.
- **With nothing shown, none of it runs:**
  - `Backend::syncState` gets the person's own arrays, uncopied;
  - the tone variant is compiled out;
  - nothing is allocated.
- **Tone tables are checked,** light and dark, for contrast with the sheet, glass, selection, hover
  and the hide tint.

**Amended (2026-12-04, E2.2): face tones need no pipeline variant.**
- **Every surface pipeline reads a face's tone,** in the byte it already reads for the face's state.
  The solid, ghost and shell passes take the tone's look; a cap keeps its part's.
- **Measured** on PLE120, the 100k rack and the 10M-triangle STL, in Metal and Dawn: with nothing
  shown, frames are the same as before; with toned faces shown, the same as without
  (`Docs/measurements/extensions/e2.md`).
- **A variant would double the surface pipelines built at start,** for no gain.
- **Each style has one tone table,** for its own sheet. The tables are checked against the sheet,
  the quiet look, selection, the hide tint and one another. Hover draws over a tone, as over any
  look.
- **While a layer tones anything, the parts it doesn't tone are quiet,** focused or not. The focus's
  context (decision 8) then picks between quiet, glass and hidden. From 0.15 the quiet look keeps
  a quarter of each part's own colour, so the parts still tell apart; the tones are checked
  against those traces too (`tone_test.cpp`).

**6. Marks: the engine draws them, in the main pass.**
- **Lines** (polyline, circle, axis, box, dimension):
  - screen-space quads like the edges, with the style's widths and wobble;
  - the role picks a drafting pattern: continuous, phantom, centre, or a measure with arrows;
  - a dash's phase runs along the length;
  - the constants sit side by side in `geometry.h` and `common.wgsl`, as ADR 0019's do.
- **Hidden lines follow drafting.** Lines are drawn after the ghosts and before the view aids,
  twice against the scene's depth:
  - first where hidden, in the role's hidden pattern at reduced ink, so the model's creases print
    over them;
  - then where seen, whole, erasing the model's ink beneath as the view aids do.
  - Nothing reads tile memory, and nothing goes back to the CPU.
- **Meshes become a small scene document of their own,** packed as imports are (by the import
  helper, the import worker or `gcli`).
  - They are lit, edged, outlined, cut and capped like any part, in their tone.
  - The tree, framing, the gallery's facts and see-through all leave them out.
- **Picking:** marks write pick ids in a reserved range, so picking and hovering one take the
  existing path.

**Settled in building it (2026-12-05, E3):**
- **Laid out when layers change, not per frame.** `annotate/marks` turns the shown layers' shapes
  into strokes in world units, at every placement their `in` names: one instance each, a strip of
  four corners. Nothing is built, sent or drawn while no layer has shapes.
- **The pattern constants** sit side by side in `annotate.metal` and `annotate.wgsl`, the only
  shaders that use them; the stroke's flags are in `gpu_types.h`.
- **The two passes:** where hidden, thinner, at half ink (about a third for limits and measures),
  writing neither pick ids nor ink, so the model's lines print over it; where seen, erasing ink
  and writing the item's pick id, but not the depth copy, so no outline or fold is drawn along a
  mark.
- **Joints:** a stroke is carried half its half width past an end to fill a corner, but not where
  it runs on smoothly (under 12 degrees) into the next, as round a circle. Carried there, joints
  were drawn twice, which cost about a third of a circle's fill and stretched its pattern.
- **Picking and hovering:** a click on a mark focuses its item, and again leaves it; nothing is
  selected. Hovering a mark shows nothing yet.
- **A frame (`in`) is a part's or a body's:** every place the target names must share one transform,
  or the shape is reported `unsupported`.
- **The view's depth range takes in the marks,** as far as a hundred times the model's radius;
  further, a mark is cut off rather than thinning the model's depth.
- **A focused item of shapes alone** shows the rest of the model in the context, and frames its
  marks.
- **Meshes come in E3.2.** They are read and checked now, and reported `unsupported`.
- **Cost:** with 101,000 strokes at 2880×1800, Dawn draws them in 0.1–0.25 ms, inside its budget.
  Metal takes 0.4–1.3 ms, against a budget of 0.3: nearly all of it is fill at four samples a pixel,
  in both passes. Orbiting PLE120 with 1,000 items holds the display's rate as often as with none.
  A single pass on Metal, reading the depth copy for where a mark is hidden, is the way to more if
  it is needed (`Docs/measurements/extensions/e3.md`).

**Settled in building it (2026-12-05, E3.2):**
- **A request, packed as a file is imported.** `annotate/marks` writes the shown layers' meshes into
  one request (`format/mesh_request.h`): the meshes, their placements, points and triangles. The
  importer packs each mesh as an STL file's triangles are, one part placed at each of its
  placements, in order, into a cache file of their own. It reads the request as untrusted, as any
  file, and `fuzz_mesh_request` fuzzes the reader.
- **Who packs:**
  - the Mac app: the import helper, its file kept in the cache under the request's XXH3-128, so a
    layer shown again is read back, not packed again;
  - the page: an import worker of its own each time;
  - `gcli` and pictures: in the process (`GeoRenderOptions.pack_meshes`).
  - A host that can't pack reports each mesh `unsupported`.
- **The drawn scene is the files' then the meshes'.** The core keeps the meshes as a document
  marked as an annotation, and gives the renderer the two together; the tree, framing, the facts
  and see-through use the files' scene alone. With no meshes the renderer gets the files' scene
  itself, as before. Occurrences carry the mark (`kOccurrenceAnnotation`), and the surface shaders
  leave such occurrences out of see-through's id views and of the shadow pass.
- **State and looks:** while meshes are drawn, the composed state is on, sized for them. They take
  their tones' looks; while another item is focused, the context (ghosted in glass, not drawn when
  hidden, the quiet look when quiet).
- **A changed request drops the drawn meshes at once** and draws the new ones when they are packed:
  a moment without them. Keeping the old ones until then would show meshes the layers no longer
  have.
- **A pack that fails leaves the meshes out,** with a trace line. The file's failure event would
  read as the model failing to open. A picture whose meshes fail to pack fails, with the reason, so
  a client never gets a picture without what it asked for.
- **Picking:** the meshes' pick ids follow the files'. A click on one focuses its item, and again
  leaves it; hovering one shows nothing yet, and a mesh is no pivot to turn about.
- **Cost:** with no layer of meshes, nothing: no request, no document, no copy. On the Mac a fresh
  pack is drawn 40 ms after it is asked for, and 120 ms for a mesh of 318,000 triangles; from the
  cache, under a millisecond (`Docs/measurements/extensions/e3.2.md`).

**7. Labels: GeometryView lays them out, and the engine draws them.**
- **What is laid out:**
  - pins, whose tone shows by shape as well as colour;
  - labels on leaders;
  - dimensions' values;
  - counts where pins crowd.
- **Where:** in the core, for the camera, within the part of the view the cards leave clear.
- **How:**
  - text is set by IBM Plex Mono's single advance, as the gallery's is (ADR 0018);
  - places are taken greedily, by focus, hover, tone, then order;
  - each anchor has candidate places around it, checked against a grid for collisions;
  - leaders never cross;
  - a margin keeps a label where it was until another place is clearly better.
- **Drawing:**
  - all glyphs come from one distance-field atlas of Plex Mono, made by a tool and checked in, so
    every surface draws the same ones;
  - it is loaded with the first label;
  - it holds Latin-1, Latin Extended-A, Greek and the drafting signs (⌀ ± ° × ∠ µ); a glyph it lacks
    is reported;
  - labels draw after the composite on Metal, and after the samples are accumulated on WebGPU, so
    outlines never print over them and they are not jittered.
- **Hits:** pins and labels are hit-tested against the core's own layout.
- **Pictures lay out from cold,** with no history, so the same model, view and layer always give the
  same pixels.
- **Several extensions' labels share one layout,** so none collide. The alternative, each extension
  placing its own, was the prototype's: 1,700 lines, and still jittering.

**Settled in building it (2026-12-05, E4.1: the atlas, the text pass, dimensions' values):**
- **The atlas** (`Tools/label_atlas.py`) is a signed distance field, 32 pixels to the em, holding
  6 pixels either side of an edge: 392 glyphs in 896 × 650, a 128 KB PNG, the same bytes each time
  it is made. `render/label_glyphs.h`, made with it, lists the code points and the cells' metrics.
- **Plex Mono has no Greek and neither ⌀ nor ∠.** Greek capitals shaped as Latin ones, and Δ, Ω, µ,
  ο and π, are Plex's own glyphs; the other Greek letters, ⌀ and ∠ come from DejaVu Sans Mono
  (Bitstream Vera license), brought to Plex's cap height and centred in its advance. A typeface
  choice, easy to undo: the tool takes any font for them.
- **Loaded with the first label:** on the Mac the PNG is built into the engine and read with ImageIO,
  its grey as stored, never colour managed; the page fetches it from beside its engine
  (`build/label-atlas.png`) when the renderer asks. With no labels, neither reads it.
- **Drawn twice, in the composite's own pass:** every glyph's halo, in the sheet's colour, then
  every glyph's ink, so no halo covers a neighbour's ink. Premultiplied over the frame, no depth:
  the model never covers a label. On WebGPU in the composite pass, after the samples are
  accumulated, so labels are never jittered. Each pass draws a glyph only over its ink's bounds in
  the cell (the tool records them), grown by as far as that pass can colour: about half the pixels
  of whole cells, for the same picture.
- **The renderer takes glyphs, not text:** `Backend::syncLabels` gives it quads (`LabelGlyph`: a
  cell and its ink's bounds, a place in pixels, a scale, ink and halo), laid out by the core; a
  renderer knows no text.
- **Same bits natively and in WebAssembly:** the layout projects the camera itself, from its pose,
  rather than through `nav::Camera`, whose code is built with fused multiply-adds natively and has
  none in WebAssembly, and takes a tangent by series rather than from a library. The text setter is
  built without fused operations too. A test pins one layout's hash in both builds.
- **Dimensions' values:** set level, beside the line's middle, on the side facing up the screen,
  3 points clear; on the other side if the first would leave the view, else slid in whole. Left out
  while the middle is cut away, off the view or behind the eye. In the shape's tone; stepped back to a third while
  another item is focused, as the line is.
- **A glyph the atlas lacks** is drawn as `?`; the report's `missingGlyphs` lists the text.
- **Cost:** with no values, nothing: no layout, no sync, no atlas. With them, the layout runs on
  frames that are drawn anyway, and is sent only when it changed
  (`Docs/measurements/extensions/e4.1.md`).

**Settled in building it (2026-12-05, E4.2: pins, labels, leaders, counts):**
- **Pins are shapes, not glyphs:** the text pass draws them from their exact distance, beside the
  atlas's glyphs, so they stay sharp at any size and need no cells. One per tone: critical a
  triangle, caution a diamond, accent a square, note a disc, partner a hexagon, reference a ring;
  each in its tone's colour, outlined in the style's ink. A design choice, easy to change: the
  shapes are a dozen lines of each shader. Leaders and counts' discs are the same kind of quad.
- **Labels and leaders are in the style's ink,** not the tone: in the tone, a caution label on a
  part toned caution, or a partner's pale pink on the paper, could hardly be read. The pin beside
  each label carries its tone. Dimensions' values keep their tone, as their lines do.
- **Which items:** those with a `label` or an `anchor`. The anchor, if none is given, is the centre
  of the item's marks, else of every placement of what it names.
- **The layout** (`annotate/layout.cpp`), in order: pins on the view, ranked by focus, hover, tone
  and order; crowds, each pin joining the first pin ranked before it within 2 points edge to edge,
  and counts whose discs would touch merging until none do; pins and discs take their room; then
  values; then labels, each trying eight places beside its pin and the same eight farther off on a
  leader. One grid holds every box and leader taken. A leader may not cross another nor pass
  through anything but its own pin's box.
- **Stability, in place of a margin:** the margin of the decision moved labels back to better
  places, and an orbit moved some twenty times a turn. Instead, a label stays where it is while it
  fits, and the labels that can stay are laid out before those that must move, so a label that
  moves takes only room no other was in. One that has just moved hides, rather than move again,
  for 90 frames; one on a leader comes back beside its pin after them. Over a turn in 1° steps of
  60 crowded pins, no label moves more than 4 times, none goes back within 10 frames, and the view
  shows 69% of the labels a picture of each frame would. A pin that was in a count stays in it
  until 1.3 times as far.
- **Hits:** the layout lists what a click can land on, from the bottom up: discs, pins, labels.
  A pin or label focuses its item. A count brings the view nearer, the same way, by as much as
  spreads its pins four crowds' widths apart, from 1.5 to 8 times a click; framing the count's
  anchors instead flew a part-centred count into a view 0.5 mm across. A count whose pins lie
  within a pixel of one another focuses its first item. Under a label or pin the pointer lights
  nothing on the model.
- **The overlay's cube and scale bar** are kept clear, as the cards are, wherever they are drawn
  (`render::overlayAreas`); a pin under them is left out.
- **Pictures** lay out with no history: the first layout of the live view is the same.
- **Cost** (`Docs/measurements/extensions/e4.2.md`): 500 labelled pins lay out in 0.17 ms natively
  and 0.29 ms in WebAssembly; 5,000 crowding in 0.91 ms and 1.75 ms.

**Settled in building it (2026-12-05, E4.3: the detail card):**
- **The core lays the card out as a display list,** the gallery's own items (ADR 0018), through a
  small panel builder (`gallery/panel.*`: blocks, rules, a kind line with an aside, wrapped text,
  tone dots) that E6's declared panels will reuse. The Mac paints it with Core Animation layers and
  the page with positioned nodes, each setting text as its gallery does, so the two draw the same
  lines in the same places: the card's box agrees within a point at 1440 × 900, and the Mac's
  snapshot and the page show the same wrapping, line for line.
- **What it shows:** the tone and layer with the item's place among the shown items, the title (three
  lines at most), the placement framed once stepped to, the body, and what each emphasis named,
  or, muted, what it asked for and why nothing answered. Eight names at most, the rest counted.
- **Where:** in the selection card's place, 286 wide, with the selection card below it while both
  show; on a phone, across the top under the masthead, a third of the view at most. A taller card
  scrolls. While an item is focused, the clear area loses the card's width (or, on a phone, its
  height), so the item is framed beside it. A design choice, easy to change: the place and the
  insets are each a few lines in each front end.
- **When:** laid out when the focus, the look or the layers change, never per frame, and sent only
  when its bytes change (`GeoEventDetailChanged`, `geo_engine_detail`, `geo_web_detail`). With
  nothing focused nothing is laid out.
- **Text:** wrapped by code points at the single advance, between words, a word longer than a line
  broken; control characters dropped. Characters Plex Mono lacks are drawn from each toolkit's
  fallback font, still counted as one advance. The card is chrome: pictures don't show it.
- **Cost** (`Docs/measurements/extensions/e4.3.md`): a typical card lays out in 2.3 µs natively and
  3.1 µs in WebAssembly; the heaviest a layer allows (a 4 KB body, a title cut at three lines,
  eight names) in 37 µs and 49 µs.

**8. Focus and the camera.**
- **Focusing an item:**
  - frames its box, or its targets' and shapes' box, in the clear area;
  - flies to look from its direction, if it gives one;
  - cuts its section;
  - quietens the rest: quiet by default, or glass or hidden as the person sets it (at the foot of
    the Annotations list; see below).
- **Sections become planes in millimetres, at any angle,** up to six (enough for a box), in the C
  API, in wasm and in pictures. Today's three axis cuts at a fraction of the bounds remain.
- **Leaving the focus** returns the camera and section the person had.
- **Keys step through the items,** and through the placements of a part.

**Settled in building it (2026-12-04, E2.3):**
- **A section the person sets while focused replaces the focus's,** and is still theirs after it.
- **A focus is held by its layer's and its item's ids,** so a layer set again keeps the focus while
  the item is still in it, and ends it otherwise.
- **An item with no frame and nothing resolved** cuts its section and leaves the camera where it is.

**Settled in building it (2026-12-04, E2.5):**
- **The context is set at the foot of the Annotations list, not in Settings:** it is chosen where
  focusing is done, and seen while it matters. Each viewer remembers it (the page in its storage,
  the Mac app in its defaults). A request from an AI app's tool that names a context shows it there
  without changing what is remembered.
- **The list is the Structure card's, behind a Parts | Annotations switch** that shows only while a
  layer does. A third segment beside Library and Structure didn't fit the card's header beside its
  buttons. The first layer to arrive shows the list.
- **A layer's eye hides it** (`geo_engine_show_annotations`): its tones and its focus go, and its
  items are passed over by stepping and can't be focused until it shows again. It stays loaded, so
  showing it again costs no resolving.
- **The places of an item are the tree nodes its resolved targets name,** in tree order: a part's
  placements, or the parts and bodies several targets name. Each is framed from the current
  direction. The focus message says which place of how many.
- **Keys:** `]` and `[` step through the items, `}` and `{` through the places. In the Mac app they
  can be changed in Settings like the others.
- **Searching the list** came in 0.10 (ADR 0022): by title, label, group and id.

**9. Several layers at once.**
- **Each layer is shown or hidden on its own.**
- **Tones:** where two layers tone the same target, the stronger tone wins, in the order of
  decision 3, whatever order the layers came in. The report lists such targets.
- **Shapes** all draw.
- **One focus, across all layers.** While an item is focused, other layers' tones become part of
  the quietened rest, and their labels shrink to pins.
- **A layer belongs to the session that made it,** and only that session can change it.

**10. The protocol, `geometryview.api/1`.**
- **Transport:** JSON-RPC 2.0 over a `/client` WebSocket on the launcher's server, on 127.0.0.1.
- **Authentication:**
  - A client presents a token of its own, read from `~/.geometryview/run.json` (the folder 0700, the
    file 0600). Only the person's own programs can read it.
  - A request carrying an `Origin` header is refused. Browsers always send one, so no website can
    connect.
  - The page keeps its own token and checks (ADR 0016).
- **The handshake:** a client says `hello`, naming the protocol versions it speaks. The viewer
  answers `welcome`, the capability report:
  - its version and its surface;
  - the schemas it reads;
  - its shape and target kinds, tones and contexts;
  - its limits.
- **Methods:**
  - open, describe and structure (with addresses);
  - setting, patching, clearing and listing layers;
  - focus;
  - getting, setting and framing the camera;
  - section;
  - picture and pick;
  - subscribe.
- **Events go only to clients that subscribed:**
  - model, selection, hover, pick, camera, style, focus and command;
  - hover and camera at most once a frame, only when they change, the newest winning;
  - nothing while the view is still.
- **Versions:**
  - an addition raises the minor version;
  - a breaking change needs `api/2` and an ADR;
  - version 1 stays a preview until the first outside extension has been rebuilt on it.
- **The status card lists the clients connected,** each with Disconnect.

**Settled in building it (2026-12-05, E5.1: the protocol in the launcher and the page):**
- **Where clients are listed.** The status card stands in the middle of the view and shows only
  messages, so connected programs are listed in the masthead, each with Disconnect. They sit beside
  the file's name, on a row already as tall as its pills, so the cards below keep their place. The
  list shows with no file open too.
- **run.json.**
  - Written only by a launcher that holds the preferred port. One that finds it taken serves a page
    of its own, and clients reach the first.
  - It goes when its launcher stops; a signal stops the launcher as `exit` does.
- **The page's token is kept** in the same folder, so a page left open joins a restarted launcher.
  That fixes pre-existing issue 2; ADR 0016 is amended.
- **Ownership by prefix.** The viewer knows a client's layer `review` as `c<session>:review`, and
  everything the client hears is translated back to its own ids. The engine needs no idea of
  sessions.
- **The engine answers questions as events.** `geo_engine_ask` (camera, pick, selection, files) is
  answered by `GeoEventAnswer`, so the Mac engine's thread and the page's loop answer alike.
  - A pick the page can't answer yet waits in the core. The page reads ids back only around one
    point, so the next frame drawn, or the copied probe of a still view, reads them at the pick.
  - Reports (`geo_engine_set_reports`): the camera as it is drawn, at most once a frame, and the
    person's clicks, before they select. Neither runs until a client subscribes.
- **Backpressure.**
  - Past 4 MB unsent, events wait. Camera and hover keep only the newest.
  - Past 1,000 waiting, the client is closed.
  - Also 1,000 requests a second, and 64 at once.
- **Found on the way:** the HTTP server keeps sockets half open, so a program or browser that went
  without a close frame lingered as a session or a page. The launcher now ends the connection when
  its peer does.
- **Pre-existing issue 3 fixed:** the iPhone shell's loopback server answers only requests whose
  Host names it.
- **Cost:** with no client subscribed, the engine makes no report and the page sends nothing. The
  page's engine grows by 0.86%. Measured in `Docs/measurements/extensions/e5.md`.

**11. The Mac app: files first, then one network service.**
- **From the start, layers reach it as files:**
  - `<model>.annotations.json` beside the model, opened as a related item and followed as it
    changes;
  - a file opened or dropped;
  - a file the launcher opens in the app for `open_in_viewer`.
- **Pictures for clients come from `gcli`.**

**Settled in building it (2026-12-04, E2.4):**
- **macOS grants a sandboxed app a file beside one the person opened only when their names differ
  in the last extension alone** (`NSIsRelatedItemType`). `motor.annotations.json` beside
  `motor.step` isn't such a file, and a dotted extension declared as a related type stops the app
  from launching. Measured: `motor.json` was granted, `motor.annotations.json` refused.
- **So the layer beside a model shows where the app may read the model's folder,** one connected in
  the Library, which is where the person's models usually are; elsewhere, once its folder is
  connected, or when the layer file itself is opened or dropped. The name stays
  `<model>.annotations.json`, as extensions write it on every surface. A name with one extension
  would let a model opened from anywhere show its layer at once; that change, to the convention
  extensions follow, is the person's to make.
- **Check and picture runs of the app put its settings back as they quit** (`--snapshot`,
  `--chrome-check` and the rest), since its container can't be relied on to be readable from
  outside.
- **The app never holds a network entitlement.** The import helpers inherit its sandbox
  (`com.apple.security.inherit`), so the processes that parse untrusted STEP and STL files would
  gain it too. *Changed by ADR 0023, X5 (2026-12-06):* WebKit, for extensions and their panels,
  starts only in an app that holds it; the helpers are now started by an XPC service whose sandbox
  has nothing, and inherit that, so no process that parses a file can reach the network still.
- **One network service inside the app bundle** is the only GeometryView process on the Mac that
  holds `com.apple.security.network.client`. It is an XPC service, signed with entitlements of its
  own.
  - It carries live client sessions: it dials the launcher and relays the protocol to the app over
    XPC.
  - Later, it reads remote storage (ADR 0021), handing the importer an open descriptor, as the
    importer is handed files now.
  - It never parses a model.
- **The rule, on every surface:** network access lives only where model files are never parsed. That
  means the launcher, the iPhone shell's native side, this service, and the person's own clients.

**Settled in building it (2026-12-05, E5.2: the Mac app's network service):**
- **The spike's three questions:**
  - **Its entitlements are its own.** `Contents/XPCServices/GeometryViewNetwork.xpc` is signed with
    the sandbox, `network.client`, and read-only `~/.geometryview`. The last is a home-relative
    temporary exception, which Developer ID allows; the App Store would question it. The app's
    entitlements are as they were.
  - **The helpers gain nothing.** Measured by `Launcher/test/app.test.mjs`: a connection to the
    launcher's port, from the app and from a probe signed as the import helpers are, fails with
    "Operation not permitted". The service connects.
  - **Notarizing** needs the Developer ID, so it wasn't run. `mac_release.sh --check` signs inside
    out and verifies.
- **How the app joins.**
  - When a client opens a file in the app, the launcher sends it `geometryview://connect` if it
    hasn't joined.
  - The service reads run.json and dials `/viewer`.
  - The app answers the launcher's requests as the page does (`Programs.swift`).
  - The launcher holds viewers of two kinds, and requests go to the one used last.
- **Files reach the app as the person's do,** so its sandbox is granted each. The launcher tells the
  app to expect the file (opened or added), opens it with the app, and asks when it is in.
- **`open` goes to the app on a Mac that has it** when no viewer is connected; `where` chooses.
- **Pictures:** what the person sees comes from the app; other views from gcli, with one file open.
  The launcher checks and normalises a view as `render_view` does, for the page too, which had been
  passed style names as given.
- **The engine describes the scene for `describe`:** `GeoAskScene` gives faces, triangles and
  bounds.
- **Found on the way:**
  - A pick over nothing drawn waited forever, on both renderers.
  - A pick asked just after the camera moved answered from the frame before.
  - **The fix:** the core numbers its frames, and a pick waits for the frame owed when it was asked.
    The renderer says when it can read that frame at the point (`Backend::canRead`): Metal once the
    frame has finished, WebGPU once a probe from it has come back.
- **Test copies of the app** take their own bundle id, `com.aalok.geometryview.e2e`, so their
  settings and caches are their own. macOS keeps the container it makes for it.
- **Cost:** with no client, the app makes no XPC connection and the engine no report. The frame
  number is one counter.

**12. Commands and panels are declared, not coded.**
*Replaced by ADR 0023, decision 5: declared panels stay, and HTML panels join them.*
- **A client can declare panels.** A panel's rows are headings, text, keys and values, lists,
  toggles, buttons and choices. There is no text input in version 1.
  - The core lays panels out as display-list items (ADR 0018).
  - The Mac's and the page's existing painters draw them, so the two agree within a point.
- **A client can declare commands:** a title, a suggested key, one of GeometryView's icons, and a
  place.
- **Keys:**
  - GeometryView's own keys win; between clients, the first to ask wins.
  - A key refused is reported.
  - Every key is listed in the shortcut sheet under its client's name.
- **Using a panel or a command sends an event to the client that owns it.** Panels and commands
  therefore reach every surface, the Mac app included, with no code of anyone else's running in
  GeometryView.

**Settled in building it (2026-12-05, E6: commands and panels):**
- **Where they show:** a third view of the Structure card, Programs, beside Parts and Annotations.
  It shows when the first program declares anything, in place of the Library if that was showing,
  and with no file open too. Each program is listed under its name: its commands as buttons, each
  with its key, then its panels.
- **Not done, and reversible:**
  - **Icons and places.** Decision 12 gives a command one of GeometryView's icons and a place, such
    as the toolbar. Commands are buttons in the Programs view alone, and take no icon. A field for
    either can be added without breaking a program.
  - **Text input,** as decided.
- **Keys:** a letter or a digit, or `shift+` and a letter. Shift with a digit types a sign, which
  keyboards differ on, so it is refused. GeometryView's keys are those the person has bound (the
  Mac's key map, which they can change), and the first program to declare wins between programs.
- **The core does all of it** (`Engine/annotate/programs.*`, `core_programs.cpp`): reads the
  declarations within limits, grants keys, lays the view out as a display list 258 points wide
  (the detail card's), and says which program to tell. The Mac and the page paint it with the detail
  card's painter, so the two agree as the detail card's do (E4.3). Native and wasm layouts are
  byte-equal (`-ffp-contract=off`, as for all of `annotate`).
- **The launcher holds each session's declarations,** and sends every program's to the viewer
  together, in the order they first declared, when any change, when a viewer connects, and when a
  session closes. The viewer answers with what they came to; each program hears its own part.
- **A toggle flips and a choice is taken at once,** and the program is told. A program that
  changes a value itself sends its panel again.
- **`command` events are sent to the owning program whether it subscribed or not:** a program
  that declares a command means to hear it.
- **Any program may list and run another's commands** (`commands.list`, `commands.run`), as MCP's
  `run_command` does. A client is trusted as the person is (decision 10): it could press the key.
- **Cost:** nothing until a program declares. A change to a panel draws no frame of the model,
  measured on the page as 0 GPU submits after a toggle. The page's engine grows by 2.3%
  (`Docs/measurements/extensions/e6.md`).

**Settled in building it (2026-12-05, E7: the kit for extension authors):**
- **One check, in the core** (`Engine/annotate/check.*`): what the label tests held the layout to
  (nothing over anything else, or over the view cube or scale bar; nothing off the view; no leader
  crossing; every pin drawn or counted), a turn round the view measured as the live view lays it
  out, and whether a focus is seen. The tests use it, and pictures measure it on request
  (`GeoRenderOptions.check_layout`, `GeoThumbnail.layout_report`).
- **`gcli annotate-check`** draws a layer in a matrix of directions, styles, projections, sizes and
  pixel ratios, with each of its items focused, and holds every picture to the check, the layer's
  report to every target resolved, and, given approved pictures, each picture to its approved one.
  `geometryview annotate-check` runs it with the launcher's engine: a source build's, or the
  release's, signed and notarized, downloaded into `~/.geometryview/native`
  (`geometryview-native-mac.zip`; used only if it is the launcher's own version, since another
  version's may read and write another cache format). The npm package stays without it.
- **Approving keeps the labels' layout exactly, the picture within a tolerance.** The picture's
  tolerance allows for one GPU against another, and so lets a label changed by a few letters
  through; the layout's hash does not. `--layouts-only` keeps the layouts alone, as GeometryView's
  own checks do (the pictures, with the paper's grain, are about 250 KB each).
- **GeometryView's own visual tests run on it:** every golden picture of a layer is held to the
  check too, and `ctest` checks two layers like the examples write, in the whole default matrix,
  against their approved layouts.
- **Found by it, and changed (reversible):**
  - **Pins that would crowd with a focused pin are left out while it is focused.** They were a
    count under it, whose disc, wider than a pin, took the places its label turns between: turning
    the view, the focused label went back and forth within 3 frames.
  - **A focus frames at least a tenth of the file's largest side.** An item of a point alone flew
    in until the view was nanometres across.
  - **The focused label's moves are counted apart.** It never hides, so it moves where it must; it
    is held to never going back and forth, and the others to at most four moves a turn.
- **Two examples,** each one file: review pins kept beside the model, and a measuring tool built on
  picks. **Types** for the client, the protocol and layers (`client/index.d.mts`), tested against
  the schema and the launcher. **The guide:** `Docs/EXTENDING.md`.

**13. Not in version 1.**
*Replaced by ADR 0023, decisions 2 and 4: code in the viewer, drawing and hooks are version 2's.*
- **Code in the page.**
  - When it comes, a module runs in a Worker, with no DOM. It speaks the same JSON-RPC over
    `postMessage`, declares its UI, and asks for permissions in a manifest.
  - Network access is one of those permissions: off by default, and limited to the origins the
    manifest lists.
  - A Content-Security-Policy comes first.
  - One program can then run as a Worker or as a client.
  - The Mac app runs none: its users run the same program as a client.
- **File formats.** A later ADR: an importer as a WebAssembly module in the import worker and the
  import helper, writing the cache format through the packer.
- **Remote storage (ADR 0021).** Folders on S3, viewed on every surface without copying them to the
  device, following decision 11's rule.
- **Also later:** scalar fields (with GeometryView's colour maps and a legend), detail insets,
  choosing the best view, and triangle targets.

**14. What stays out.**
*Replaced by ADR 0023, decision 10, which no longer keeps out HTML, styles or colours.*
- **Domain concepts:** rules, lint levels, fixes, simulation units, review workflows. The tones are
  general emphasis, and the item list is a list of items.
- **An extension's own** HTML, styles, colours or fonts.
- **Anything fetched because a layer names it.** GeometryView fetches no URL a layer gives.
- **Code fetched over the network.**
- **A marketplace.**
- **A dependency on any one extension.** GeometryView builds, tests and ships alone.

## Order of work

Each milestone lands on Metal and WebGPU, the Mac app and the page (and with it the iPhone), `gcli`
and MCP together. The prototype shows what a browser-first order leads to.

| | Milestone | What it brings |
|---|---|---|
| E0 | This ADR, the schemas, the examples | |
| E1 | Addressing | Cache format 6 |
| E2 | Emphasis and focus on every surface | The first useful release |
| E3 | Marks | |
| E4 | Labels and the detail panel | |
| E5 | The protocol | The Mac's network service |
| E6 | Declared commands and panels | |
| E7 | The kit for extension authors | A test harness, through `gcli` |

Remote storage gets its own ADR 0021 and milestones once E2 has shipped. Its Mac side is the network
service of E5, built once for both.

**Every milestone must show no cost while nothing is loaded:**
- the same frame time as before, in alternating runs (ADR 0019's method);
- no idle frames and no wakeups;
- no allocation;
- no startup cost;
- the wasm at most 3% larger.

## Consequences

- **Every surface shows a layer alike,** pictures included, because one core and two renderers do
  all of it.
- **Costs stay off until used.** A viewer with no layer pays nothing, and a client pays nothing
  until it subscribes.
- **Cache format 6 makes every cached file import once more.**
- **Labels draw a fixed set of glyphs,** while panels, painted by the front ends, keep all of
  Unicode.
- **The Mac app gains one bundled service,** and only that service gains a network entitlement.
- **The iPhone and the hosted site take layers as files only,** since neither runs a launcher for
  clients. Code in the page would be their way to run extensions.
