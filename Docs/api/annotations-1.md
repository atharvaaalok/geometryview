# Annotation layers, version 1

`geometryview.annotations/1`: a document that says what to show on a model, never how to draw it.
The schema is `annotations-1.schema.json`. The decisions behind it are in ADR 0020.

**Status: preview.** GeometryView 0.8 and later show all of it, on every surface: the Mac app, the
browser, the iPhone, `gcli`, and the pictures AI apps get. It stays a preview, open to change, until
the first outside extension has been built on it. To start, read [EXTENDING.md](../EXTENDING.md).

## A first layer

A design-review note on a gearbox: two parts toned, a point marked, and a view to look from.

```json
{
  "schema": "geometryview.annotations/1",
  "id": "review",
  "title": "Review notes",
  "model": { "name": "gearbox.step", "bytes": 25247103 },
  "items": [
    {
      "id": "n1",
      "title": "Check clearance",
      "label": "Clearance?",
      "body": "The cover may touch the shaft's retaining ring.",
      "tone": "caution",
      "emphasis": [
        { "target": { "occurrence": ["#16", "#412"] }, "tone": "caution" },
        { "target": { "occurrence": ["#16", "#977"] }, "tone": "partner" }
      ],
      "shapes": [{ "kind": "point", "at": [12.0, 40.5, 8.0] }],
      "view": { "frame": { "min": [0, 30, 0], "max": [25, 50, 16] }, "from": [1, -1, 0.6] }
    }
  ]
}
```

`examples/` holds a layer for each kind of extension ADR 0020 was tested against:

| Example | Extension |
|---|---|
| `findings` | a linter |
| `review` | design review |
| `stress` | simulation results |
| `toolpath` | manufacturing |
| `measure` | measurement |
| `agent` | an AI agent |

## Showing a layer

| Where | How |
|---|---|
| The Mac app | The layers beside a model show with it where the app may read the model's folder, one connected in the Library: those written later too, each again whenever it changes, and one deleted goes. A layer file opened or dropped shows over what is open, and is followed too. |
| The browser and the iPhone | A layer file opened (⌘O) or dropped shows over what is open. The layers beside a model opened from a folder connected in the Library show with it, as on the Mac. The page isn't told when a file changes, so while the model shows, it looks every 2 seconds for layers new, changed or gone. |
| A link | (0.16) `?import=/examples/mount.step&layer=/examples/mount.annotations.json&focus=n1` opens the model with the layer over it and the item focused, from the viewer's own site alone; a page of that site can show it embedded, with `embed=1`. See [links.md](links.md). |
| `gcli render` | `--annotations layer.json`, with `--focus ID` and `--context quiet\|glass\|hidden` to focus an item, `--place N` (0.10) to frame its place `N`, and `--report` to print how its targets resolved. |
| AI apps (MCP) | `render_view` and `open_in_viewer` take the document whole as `annotations`, or its path as `annotations_file`, with `focus`, `context` and (0.10) `place`. Their answer gives the report. |
| C API | `geo_engine_set_annotations` and `geo_engine_focus`; pictures take `annotations`, `focus` and `focus_context` in `GeoRenderOptions`. |

**The layers beside a model** are its own, `motor.annotations.json` beside `motor.step`, and others
under its name, `motor.<name>.annotations.json`, the name without dots: `motor.lint.annotations.json`.

**Each layer file is a layer of its own.** One whose `id` another file shown already has shows under
that id with `-2` after it (then `-3`, and so on), so two files never replace each other. A file
changed on disk shows again under the id it had. Programs' layers are kept apart as the protocol
says ([protocol-1.md](protocol-1.md)): the viewer knows them as `c<session>:<id>`, so a file whose
`id` has that form, `c1:findings`, shows as `file-c1:findings`. So does a layer an AI app gives
`open_in_viewer` or `render_view`, where a viewer shows it.

**To check a layer** in every picture its users might see it in, `gcli annotate-check` (or
`geometryview annotate-check`) holds it to the rules here: every target resolved, no label over
another, steady while the view turns, each focus seen, each picture as approved. See
[EXTENDING.md](../EXTENDING.md).

A layer goes on the open file its `model` names, else the first, and shows once that file's model is
in. A layer with the same `id` as one shown replaces it. A file closed takes its layers with it.

**The Annotations list.** In the Mac app and the browser, once a layer shows, the Structure card
gains a switch, Parts or Annotations, and shows the list:
- each layer, with its title, its number of items, and an eye that hides or shows it. Choosing the
  layer's row folds its items away;
- a search at the top (0.10): it keeps the items whose title, label, group or id has what is typed,
  in every layer, folded or not. Return focuses each in turn; Escape clears it;
- each item, with a round mark in its tone's colour and its title, and a warning mark where one of
  its targets did not resolve. Items of a `group` (0.10) are listed under its heading, after those
  of none;
- choosing an item focuses it, and choosing it again leaves it. The item focused is marked as
  selected, and while the view frames one of the places it names, the row says which of how many;
- at the foot, how the rest shows around a focused item: quiet, glass or hidden. The viewer
  remembers it. A picture or `open_in_viewer` that asks for a context shows it there without
  changing what is remembered.

**Pictures** with a focus are framed as the live view frames it: from the item's `from`, else from
the picture's own direction. A section the picture asks for, axis cuts or planes at any angle
(`--plane px,py,pz,nx,ny,nz`, up to six), replaces the item's.

## The document

| Field | | |
|---|---|---|
| `schema` | required | `"geometryview.annotations/1"` |
| `id` | required | The layer's id. Letters, digits and `. _ : -`, 64 at most. A layer with the same id from the same session replaces it. |
| `title` | required | Shown in the Annotations list, 120 characters at most |
| `producer` | | `{name, version}`: the program that wrote it |
| `model` | | The file the layer was made for: `name`, and optionally `bytes` and `hash` (below) |
| `show` | | (0.10) How much its items show until they are focused: see Disclosure. Each item may say otherwise. |
| `items` | required | The things the layer shows, in order |

**The model.**
- **`name`** is the file's name, with no folders.
- **`bytes`** is its size.
- **`hash`** is its XXH3-128 as 32 lowercase hex digits, the hash GeometryView's cache keeps.
  - A client gets it from `describe` (`protocol-1.md`).
  - A program reading the file itself can compute it with any XXH3 library.
- **When any of the three differs from the file shown,** the layer still shows. Its items are
  resolved as usual, and the layer is marked as made for another version.

## Items

An item is one thing to a person: listed, hovered, focused and stepped through.

| Field | | |
|---|---|---|
| `id` | required | Unique in the layer |
| `title` | required | Its line in the list, 120 characters at most |
| `label` | | Shown beside its pin on the model. 256 characters at most; a few words read best. |
| `body` | | Plain text for the detail card (see The detail card), 4,096 characters at most. Line breaks are kept; nothing else is interpreted. |
| `tone` | | The tone of its pin and of its mark in the list. If absent, the strongest tone of its emphasis, else `note`. |
| `anchor` | | Where its pin stands, a point. If absent, the centre of its shapes, else of its targets. |
| `emphasis` | | `[{target, tone}]`: parts and faces to tone |
| `shapes` | | Shapes to draw |
| `view` | | How to see it when it is focused |
| `reveal` | | Whether parts the person hid but the item names show while it is focused. `true` if absent. |
| `places` | | (0.10) The places to step through while it is focused, in its order: see Views. 256 at most. |
| `show` | | (0.10) How much it shows until it is focused, in place of its layer's: see Disclosure. |
| `group` | | (0.10) The heading the list shows it under, 60 characters at most. Items with no group come first, then each group's, the groups in the order they first come; `]` and `[` step through them in that order. |
| `facts` | | (0.10) `[{key, value}]`, 32 at most: rows of the detail card, under its body. `key` is 1 to 60 characters; `value` a string of 120 at most, or a number, written as JSON writes it. A fact that breaks this is skipped, and the report says why. |

## Disclosure

**A layer of many items can show less of each until one is focused** (0.10), so the model stays
in view and the person's own colours stay theirs. `show` says how much, for the layer, and for an
item in place of its layer's; either member may be left out.

| `show` | Value | What its items show |
|---|---|---|
| `overview`: while nothing is focused | `everything` | All of them: tones, shapes, meshes, values, pins and labels. The default. |
| | `label` | Their pins and labels |
| | `pin` | Their pins alone |
| `aside`: while another item is focused | `faded` | As their overview, at a third of their ink. The default. |
| | `pin` | Their pins alone, faded |
| | `nothing` | Nothing |

Beside a focus an item never shows more than its overview: `{"overview": "label"}` shows the others'
pins and labels, faded.

- **A focused item shows all of it,** whatever it says.
- **An item shown as a pin has one,** with no `label` or `anchor`: amid its shapes, else amid what
  it names. So it can be found, and chosen.
- **A label held back** shows while the pointer is on its pin.
- **Hovering an item** (0.10), its pin, label, marks or meshes, or its row in the list, shows it as
  its focus would while nothing is focused: its tones, all of its marks, the rest as beside a
  focus. The view stays where it is, and the item's look goes when the pointer does. Programs hear
  it as `hover` with `{layer, item}` (`protocol-1.md`).
- **The list** lists every item, as it always does; choosing one there focuses it.
- **A viewer before 0.10** ignores `show`, and shows everything.

## Tones

Six emphasis levels, from strongest to weakest:

| Tone | Means |
|---|---|
| `critical` | Needs attention first |
| `caution` | Worth a look |
| `accent` | Picked out, for no reason of concern |
| `note` | Remarked on |
| `partner` | The other party to something toned more strongly |
| `reference` | Context: a datum, a neighbour |

**A tone is a meaning, never a colour.** Each drawing style keeps its own table of tone colours,
for its own sheet. The tables are checked for contrast against the sheet, the quiet look, selection,
the hide tint, and one another. A pin shows its tone by its shape as well as its colour.

**While a layer tones anything, what it doesn't tone is quiet:** the style's plain look, with a
trace of each part's own colour in the person's colour mode, a quarter of the way to it, so the
tones stand out and the parts still tell apart (0.15; before, the same plain look for every
part). The style's finish stays the quiet one, and in styles that draw every part alike
(blueprint, technical) it is the plain look alone. The person's own colour mode comes back when
the layer is cleared. Selection shows over a tone; hover and the hide tint draw over both. A section's cut face
takes its part's tone, never a toned face's.

**Where two items or two layers tone the same part or face, the stronger tone wins,** whatever order
they came in. A face toned on a part that is toned too shows the stronger of the two. Each layer's
report lists its targets that tone what an earlier target already does (`overlaps`).

## Targets: naming a part or a face

A target names exactly one of `occurrence`, `names` or `part`. It may add `faces`.

| Form | Names |
|---|---|
| `{"occurrence": ["#16", "#412"]}` | One placed part or body, by the source ids along its path from the root |
| `{"names": ["Gearbox", ["Cover", 1]]}` | The same, by names. `["Cover", 1]` is the second sibling called Cover, counting from 0. A bare name must be unique among its siblings. `""` names a node that has none. |
| `{"names": []}` | The root: the whole model, where the file has one root. An STL file's only node is its root. |
| `{"part": "#55"}` | Every placement of a part (a definition) |
| `… "faces": ["#8812", "#8813"]` | Those faces of what the rest names |

**Source ids** are the ids the file itself gives, written `#` and the number.
- In STEP, each step of an occurrence's path is the id of the entity that placed it: an assembly
  usage (`NEXT_ASSEMBLY_USAGE_OCCURRENCE`) or a mapped item, and for a body, its solid.
  - A root is its product definition.
  - A body placed by a mapped item may also be named by its solid, where the part places that solid
    only once.
  - A part with one body lists no body of its own. Its path may still end with the body's solid.
- A face is its `ADVANCED_FACE` (or other face entity).
- A part's id is its product definition's. A solid's id also works as a `part`, and names every
  placement of that body.
- GeometryView's structure (`get_structure` with `addresses`, the protocol's `structure`) gives
  every node's path, so an extension can name what a person sees.

**Every target resolves, or the report says why:**

| Status | Meaning |
|---|---|
| `ok` | Resolved |
| `missing` | No such id or name. The report gives the step where the path failed. |
| `ambiguous` | A bare name matched several siblings, a solid one that a part maps several times, or `"names": []` a file of several roots. The report gives how many. |
| `stale` | The layer was made for another version of the file, and this target didn't resolve in this one |
| `unsupported` | The file keeps no ids of that kind. An STL file, or a STEP file read whole by the importer's fallback, keeps none, so only `names` work there. |

**A target that doesn't resolve is never toned or guessed at.**

**Triangle ranges are reserved** for a later version: an STL file's triangles are welded, grouped
and reordered on import. To show particular triangles, draw them as a `mesh` shape.

## Shapes

**Every shape has:**
- **`kind`**;
- **a `role`** (below; `feature` if absent);
- **an optional `tone`** (the item's if absent);
- **an optional `in`:** a target whose frame the coordinates are in. A shape in a part's frame is
  drawn at every placement of that part. A frame is a part's or a body's: every place the target
  names must have one. An assembly whose parts lie apart, or a part whose bodies are placed apart,
  has none, and the report gives the shape `unsupported`. A target's faces are no frame.

**Coordinates** are millimetres, in the file's frame unless `in` says otherwise. Every number must
be finite and at most 1e9 from 0 (a thousand kilometres), and so must a radius. A mark more than a
hundred times the model's size from its middle may fall outside what the view draws.

| Kind | Fields | Drawn as |
|---|---|---|
| `point` | `at` | A small cross in the role's ink |
| `polyline` | `points` (2 to 100,000), `closed` | Lines through the points |
| `circle` | `center`, `normal`, `radius` | A circle in the plane through `center`, square to `normal` |
| `axis` | `from`, `to` | A centre line, carried a little past both ends. Seen end-on, a centre cross. |
| `box` | `min`, `max` | The twelve edges of a box, aligned with its frame |
| `mesh` | `positions` (x, y, z, …), `triangles` (indices, three a triangle) | A solid: lit, edged, outlined, cut and capped like a part, in its tone (below) |
| `dimension` | `from`, `to`, `text` | A dimension line between the two points, with an arrow at each end. `text` is its value (64 characters at most), set beside the line's middle (below). |

**Roles** pick the line pattern a drawing would use:

| Role | Width | Line where seen | Line where hidden |
|---|---|---|---|
| `feature` | The style's | Continuous | Dashed (hidden line), half ink |
| `limit` | 0.7 | Phantom (long, short, short) | Phantom, faint |
| `measure` | 0.6 | Thin continuous, with arrows | Continuous, faint |
| `result` | 1.6 | Heavy continuous | Dashed, half ink |

- **Patterns are in points,** so they look alike at any zoom: a dash is 5 on and 3 off; a phantom
  14 on, 2 off, 2 on, 2 off, 2 on, 2 off; a centre line 13 on, 2 off, 2 on, 3 off. A pattern runs on
  along a polyline or circle from one stroke to the next.
- **An axis** is a centre line carried 6 points past both ends; seen end on, a cross reaching 8
  points each way. **A point** is a diagonal cross reaching 5 points each way.
- **Width, wobble and ink come from the style in use,** as the model's own lines do: a mark's
  width is the style's highlight width times its role's.
- **Where the model covers a mark,** it is drawn thinner, in its hidden pattern, at half ink, or about a
  third for a limit or a measure; the model's own lines print over it. **Where it is seen,** it
  covers the model's lines beneath it, as the view aids do.
- **Sections cut marks** as they cut the model.
- **While an item is focused,** other items' marks step back to a third of their ink.
- **Clicking a mark** focuses its item, and clicking it again leaves the focus. A mark is never
  selected, and the part under it is not picked.

**Meshes** are drawn as the model's parts are, in their tone's look: lit, with their creases and
outline in the style's ink, cut by sections, and capped where cut if they are closed. A role picks
no pattern for them. They are the layer's, not the model's:
- **The structure list, framing the model, its facts and see-through leave them out.** They cast no
  shadow, and your own selection, hiding and ghosting never reach them.
- **While an item is focused,** other items' meshes take the context: in glass they are ghosted,
  hidden they are not drawn, quiet they take the quiet look.
- **Clicking one** focuses its item, as clicking a mark does; a focus frames its meshes too.
- **The viewer packs them as it imports a file,** away from the page (the import helper, the import
  worker, or gcli), and draws them once all of a layer set's meshes are packed: they are missing for
  that moment after a layer changes. Where a viewer can't pack them, the report gives each mesh
  `unsupported`.
- **A mesh in a part's frame** is drawn at every placement of the part.
- **At most** 200,000 meshes, 2,000,000 points, 4,000,000 triangles and 2,000,000 placements are
  drawn across the layers shown together; meshes past those are left out.

**A dimension's value** is set level, whatever the line's angle, as drawings set them:
- **Beside its line's middle,** on the side facing up the screen (a line standing upright has it
  on its left), 3 points clear of the line. Where it wouldn't be whole on the view there, or a pin
  stands there (as its own item's does when that has no anchor and this is its only shape), it
  takes the other side, then either side past the pin; where none is, it slides along the edge
  until it is. Where there is no room at all, it is left out, and `annotate-check` says so.
- **In its shape's tone,** in the labels' type (below), with a halo in the sheet's colour so it
  reads over the model and its lines. It is drawn over everything: the model never covers it.
- **Left out** while its line's middle is cut away by a section, off the view, or, in perspective,
  behind the eye. **While another item is focused,** it steps back to a third of its ink, as the
  line does.
- **At every placement** of a dimension in a part's frame.

## Pins and labels

**An item with a `label` or an `anchor` has a pin:** at its anchor, else the centre of its shapes,
else the centre of what it names, else the centre of each of its places. Its label goes beside the
pin.

**An item drawn at many placements has a pin at each** (0.10): one whose shapes are all in one
part's frame, at each placement of that part, and one that names one part, placed several times, at
each placement. Its label goes beside one of them, the first on the view in the order of the tree,
and stays there as the view turns, as labels do. Its pins never count one another: crowded
together, they show as one pin, and a count (below) counts items, not pins.

**A pin shows its tone by its shape** as well as its colour, so tones read apart without colour too:

| Tone | Pin |
|---|---|
| `critical` | ▲ a triangle |
| `caution` | ◆ a diamond |
| `accent` | ■ a square |
| `note` | ● a disc |
| `partner` | ⬢ a hexagon |
| `reference` | ◎ a ring |

It is drawn in its tone's colour, outlined in the style's ink, with a halo in the sheet's colour,
4.5 points from its centre to its side. **Its label is set in the style's ink,** with the same halo,
so it reads on any part and on the sheet; the pin beside it carries the tone. Pins and labels draw
over everything, as values do: the model never covers them. A pin whose anchor is cut away by a
section, off the view or, in perspective, behind the eye is left out, with its label.

**Labels never cover one another,** nor a pin, a count or a value, and stay in the part of the view
the cards leave clear, out of the view cube's and the scale bar's way:
- **Beside its pin,** to its right; where that is taken, to its left, on a diagonal, above or below;
  then farther off, on a thin leader. Leaders never cross, nor pass over anything but their own pin
  and label.
- **Where there's no room,** the label is left out; its pin stays.
- **Who goes first:** the item focused, then the one under the pointer, then by tone, strongest
  first, then in the order of the layers and their items.
- **Longer than 40 characters,** a label is cut to 39 and ends in `…`.

**Pins that crowd become a count:** pins of different items nearer one another than 2 points, edge
to edge, are drawn as one disc in the strongest tone among them, with how many items it holds,
`×3` (0.15; a bare number before, which read as an item's label), and no labels. With the pointer
on it (0.15), it lists its items' labels beside it, a line each, strongest tone first, in six lines
at most, the last saying how many more there are where they don't fit; the pointer on a line lights that item, and choosing the line focuses it.
Choosing a count brings the view nearer, looking the same way, by as much as parts its pins, at
most 8 times a click. Choosing a count of items on one spot, which no nearer view parts, focuses
its first item, and `]` steps through the rest.

**Choosing a pin or its label** focuses its item, as choosing it in the list does; choosing it again
leaves it. While an item is focused its pin stands alone, out of any count, and is drawn over the
rest; pins that would crowd with it are left out while it is focused, under it, so its label holds
still; the others step back to a third of their ink.

**While the view moves,** a label stays where it is as long as it fits there. When its place is
taken it moves, but one that has just moved hides for a moment instead of moving again (90 frames,
1.5 seconds at 60 frames a second); one out on a leader comes back beside its pin once it may.
Pictures lay out afresh each time: the same model, view and layer give the same picture.

## Text

Labels are set in IBM Plex Mono Medium, 11 points, every character the same width, from one set
of glyphs every viewer draws alike, in pictures too:
- **Latin:** printable ASCII, Latin-1 and Latin Extended-A (U+0020–007E, U+00A0–017F).
- **Greek:** capitals and small letters (U+0391–03A9, U+03B1–03C9).
- **Signs:** – — ‘ ’ “ ” • … ′ ″ € ← ↑ → ↓ − √ ∞ ∠ ≈ ≠ ≤ ≥ ⌀.

Plex Mono has no Greek or ⌀ and ∠ of its own: Greek capitals shaped as Latin ones, and Δ, Ω, µ,
ο and π, are Plex's own glyphs; the other Greek letters, ⌀ and ∠ are DejaVu Sans Mono's, brought to
Plex's height. Any other character is drawn as `?`, and the report lists the text that has one.

## Views

The `view` of an item says how to see it when it is focused:

| Field | |
|---|---|
| `frame` | `{min, max}`: the box to fit in the clear part of the view. If absent, the box of its shapes and targets, at least a tenth of the file's largest side across, so a point is seen with what is round it. |
| `from` | A direction from the item towards the eye. Need not be of unit length. |
| `section` | Up to six planes `{point, normal}` that cut the model. Each removes the side its normal points to. Six make a box. |
| `detail` | (0.10) `{at, size, letter?}`: a detail view of a small region while it is focused. See below. |

**Focusing an item:**
- flies to fit its box in the clear part of the view (an item of shapes alone, the box of its
  marks), looking from its direction if it has one, else
  from where the person looks now;
- cuts its section. If the person sets a section of their own meanwhile, theirs replaces it;
- tones only what the item names, so other items' and other layers' tones step back;
- shows what it names that the person hid, unless `reveal` is `false`;
- shows everything else in the viewer's context, which the person picks at the foot of the
  Annotations list: quiet (the default, the style's plain look with a trace of each part's
  colour), glass (see-through, as ghosts), or hidden.

**Stepping** goes to the next or the previous item (`]` and `[`), through the shown layers in their
order as one list, and wraps around. A hidden layer's items are passed over.

**Places.** While an item is focused, `}` and `{` (⇧] and ⇧[) frame each of its places in turn,
wrapping around: the places it gives, in its order, else every placement of a part it names, or
each of the parts and bodies its targets name, in the order of the tree. An item that names one
place has nothing to step through. The Mac app's keys can be changed in Settings.

**The places an item gives** (0.10), `places`, say where to look, one at a time: a repeated fault,
each pair of parts that touch, each step of a procedure.

| Field | |
|---|---|
| `title` | What is there, 120 characters at most. The detail card shows it: `Place 2 of 4 · Left pair`. |
| `frame` | `{min, max}`: the box to fit, as the view's. If absent, the box of what the place tones. |
| `from` | A direction from the place towards the eye. If absent, the item's view's, else from where the view looks then, so the places are seen alike. |
| `section` | In place of the item's view's section while at the place; `[]` cuts nothing. |
| `emphasis` | `[{target, tone}]`: what to tone while at the place, in place of all the item tones. |
| `detail` | A detail view while at the place, in place of the item's view's. |

A place gives a `frame` or `emphasis`, or both; one that gives neither is skipped, and listed. Before
the item is focused, and while it is focused as a whole, it tones all it names, its places'
included, so the item reads whole first. At a place that gives `emphasis`, only that place's are
toned; at one that gives only a frame, all the item's. An item that has nothing to frame but its
places goes to its first when it is focused. A viewer before 0.10 ignores `places`: give the item
`emphasis` of its own too, for the overview, if it must be read there.

**A detail view** (0.10), `detail`, shows a small region enlarged while its item is focused: a
thread, a fillet, a gap between two parts that the whole view shows too small to judge.

| Field | |
|---|---|
| `at` | `[x, y, z]`: the middle of the region, in the file's units. |
| `size` | How much of the model, across, the square shows: above 0, at most 1e9. |
| `letter` | One to three letters or digits that name it, `A` if absent. |

The view keeps a square in its clear corner farthest from the spot, three tenths of the view's
shorter side across, between 96 and 360 points. It looks the way the view does, at the spot, in the
view's style, with its section and context, and with no shadow; it says `DETAIL A ×2.5`, its
magnification at the time. A ring and the letter mark the spot in the view. The square follows the
camera as the person turns the view; labels keep out of it, and what is under it can't be picked or
hovered. A view too small for the square, a spot behind the eye, or a `size` the view already shows
as large shows none. Pictures of a focused item include it where they have room: at 2 pixels a point,
640 pixels on the shorter side. Nothing is drawn, and nothing costs
anything, while no focused item has one. A viewer before 0.10 ignores `detail`.

**The focus ends** when the person leaves it (Esc, once no card is open), or when its layer is
hidden, removed, or set again without the item. A layer set again with the item keeps its focus.
Leaving brings back the camera and the section the person had.

**The person's own** hide, ghost, selection, undo, look and section are never changed by a layer or
a focus.

## The detail card

**While an item is focused, a card shows what it says,** at the top right, where the selection
card stands; the selection card moves below it while both show. On a phone it spans the top of the
view, under the file's name. The item is framed in the part of the view the card leaves clear.

From the top:
- **Its tone and layer,** after a dot in the tone's colour (`CAUTION · REVIEW`), and its place among
  the shown layers' items (`2 OF 13`).
- **Its `title`,** up to three lines; a longer one is cut and ends in `…`.
- **Which place is framed,** once `}` or `{` has stepped to one: `Place 2 of 4`, with the place's
  title after a `·` if it gives one, for the places an item gives; `Placement 2 of 4` for a part's
  placements. Two lines at most.
- **Its `body`,** below a rule: wrapped between words, its line breaks kept, nothing else read into
  it.
- **Its `facts`** (0.10), below a rule under `FACTS`: a row each, the key on the left in grey, the
  value on the right, each cut short with `…` where it doesn't fit. **Copy** beside `FACTS` puts
  them on the clipboard, a line each, the key and the value apart by a tab.
- **What it tones,** below a rule, each emphasis after a dot in its tone's colour:
  - what it named: the part's name, `× 3` for three placements of one part, `and 2 more` for
    several parts; then `· face #41`, or `· 3 faces`;
  - or, in grey, what it asked for in the file's own terms (`#21 › #45`, `demo_drive › lid`,
    `part #7`) and why nothing answered: `not found`, `3 match`, `not found in this version of the
    file`, `this file keeps no such ids`.

  Eight at most; the rest are counted (`and 4 more`).

A card taller than the window leaves room scrolls. The card is the viewer's own, as the selection
card is: pictures (`gcli`, MCP) show the view without it.

**The card folds to its head** (0.17): its tone and layer, its place, its title and which place is
framed. The round button at the right of its first line folds it, with a bar, and opens it again,
with a cross; a click or tap anywhere on the head does the same, and so do Enter and Space on the
button in a browser.
- **It stays folded or open** as the focus moves from item to item, a program's card included,
  until the person changes it, for as long as the window or page is open. A link asks for it
  folded with `card=folded` ([links.md](links.md)).
- **On a phone,** the folded card covers its head alone, and the next item is framed in the view
  below it. **On a wider view,** the folded card keeps to the right, and the item is framed beside
  it as when the card is open, so opening the card never covers it.
- **A program's card** ([protocol-2.md](protocol-2.md)) folds the same way, to its first line and
  its title; its controls wait for it to open.

## Rules beyond the schema

A viewer checks these too, and skips and reports what breaks them:

- **Ids:** item ids are unique in a layer.
- **Meshes:**
  - `positions` holds a multiple of three numbers, and `triangles` a multiple of three indices;
  - every index is less than the number of points.
- **Boxes:** a `box`'s or a frame's `min` is no greater than its `max` on any axis.
- **Coordinates:** every coordinate, and a radius, is at most 1e9 from 0.
- **Directions:** `normal`s and `from` are not zero; an `axis`'s ends differ.
- **Limits:**

  | What | At most |
  |---|---|
  | A document | 16 MB |
  | Nesting | 32 levels |
  | Items | 100,000 |
  | Shape vertices, all shapes of the layer together | 1,000,000 |
  | Labels | 10,000 |

**What a version 1 viewer doesn't know:**
- **Unknown fields** are ignored.
- **Unknown shape kinds and target forms** are skipped and listed in the report.
- **A document over a limit** is refused whole, with the reason.

## The report

A viewer answers each layer it is given with a report: how its targets resolved, or why the whole
document was refused. The protocol's `layers.set` returns it; the C API sends it as
`GeoEventAnnotations`, and the page as its `Annotations` event, once the file the layer is on has
finished opening.

```json
{
  "layer": "lint", "title": "Geometry checks", "file": 0, "stale": false, "items": 12,
  "targets": {"ok": 14, "missing": 1, "ambiguous": 1, "stale": 0, "unsupported": 0},
  "problems": [
    {"item": "gap-3", "emphasis": 0, "status": "missing", "step": 2},
    {"item": "bolt", "emphasis": 1, "status": "ambiguous", "step": 1, "count": 4},
    {"item": "fillet", "emphasis": 0, "status": "missing", "faces": ["#8812"]},
    {"item": "datum", "shape": 1, "status": "unsupported"}
  ],
  "overlaps": [{"item": "bolt", "emphasis": 0}],
  "skipped": ["Item probe, emphasis[2]: its target's form, triangles, is not one this viewer knows."]
}
```

- **`file`** is the open file the layer is on: the first whose name its `model` gives, else the
  first open.
- **`stale`**: the layer was made for another version of the file. Its `model` and the file differ
  in name, size or hash, of those the viewer knows.
- **`targets`** counts every emphasis's target, and every shape's `in`, by status.
- **`problems`** lists each target that didn't resolve:
  - `emphasis` is its place in the item's list, from 0; or, for a shape's `in`, `shape` is the
    shape's place in its list;
  - a mesh shape is listed as `unsupported` where the viewer can't pack meshes;
  - `step` is where a path failed, from 0;
  - `count` is how many matched, for `ambiguous`;
  - `faces` are the face ids not found.
  - After 1,000, `moreProblems` gives how many more.
- **`overlaps`** lists each target that tones a part or face an earlier target already tones: one
  before it in this layer, or in a layer shown before it on the same file. The stronger tone shows.
  After 1,000, `moreOverlaps` gives how many more.
- **`unreadFaces`**, where present, counts face ids not checked, because the viewer couldn't read
  those faces' records: neither found nor missing. The page, which keeps them only on the GPU,
  reads them again from the model's cache file before it reports, so this shows only where that
  file is gone or has changed.
- **`missingGlyphs`**, where present, lists the text with characters the labels can't draw (see
  [Text](#text)), with how many (`count`); they are drawn as `?`. An item's label, as far as its pin
  shows it, is `{"item": id, "label": true, "count": n}`; a dimension's value is
  `{"item": id, "shape": n, "count": n}`. After 1,000, `moreMissingGlyphs` gives how many more.
- **`skipped`** lists what was skipped as the document was read, and why. After 1,000,
  `moreSkipped` gives how many more.
- **A document refused whole** gets `{"layer": id, "refused": why}` instead; `layer` is there only if
  the document got as far as its id.

## What a layer can't do

- **Give colours, fonts, line widths, HTML or styles.** GeometryView decides how a layer looks, in
  every style.
- **Make GeometryView fetch anything.** No URL in a layer is ever opened.
- **Change the person's own state.**
