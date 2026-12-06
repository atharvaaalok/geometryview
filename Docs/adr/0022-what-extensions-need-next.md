# ADR 0022: What extensions need next: places, pins, disclosure, hover, facts and groups

Status: accepted (2026-12-06), for places, pins, disclosure, hover previews, card facts, groups
and the list's search. Detail views follow in this record as they land.

## Context

After 0.9.0 the linter's session wrote a brief of what it still lacked
(`geometry-linter/research/05_geometryview_general_needs_brief.md`). Each gap in it is also needed
by other kinds of extension: review, simulation, manufacturing, measurement, and agents. The rule
of ADR 0020 holds: GeometryView gains only what many kinds of extension need, and a program's own
ideas stay in it.

Two of the gaps are about one item that is in many places:
- **Stepping went through what an item names,** a part's placements in the order of the tree. A
  program could not say where to look, in what order, nor what to light at each place: each pair
  of parts that touch, each step of a procedure, each instance of a repeated fault.
- **An item drawn at many placements had one pin,** at the middle of them all. The reference said
  otherwise, and a row of four screws showed one pin between the middle two.

A program also could not step or set the context over the protocol, and waiting for a focus event
on an item with nothing to step through hung for its timeout.

A layer of many findings showed every one at once: tones over the person's colours, shapes and
values everywhere, so the model was hard to see before anything was focused. A program could only
leave things out of the layer, and then a focus had nothing to show either.

Hovering an item lit nothing: its pin only put its label first, its marks, meshes and list row did
nothing, and the `hover` event named parts only, though the client's types had an item form. A
person couldn't see what an item was about before choosing it, and a program never heard it.

Numbers an item stated (a stress and its limit, a feed, an author) had to be run into its body as
text, aligned by hand and copied by selecting nothing, since the card is drawn. A layer of many
items was one long list, with no headings and no way to find one.

## Decisions

**1. An item's `places`.** Each place gives a `frame`, or `emphasis`, or both, with an optional
`title`, `from` and `section`. 256 at most; the item's emphasis and its places' together are at
most 4,096.
- **Stepping** (`}`, `{`, the protocol's `focus.step {by: "place"}`) goes through them in the
  item's order. An item without places steps through its placements as before.
- **What is toned.** Before focus, and focused as a whole, an item tones everything, its places'
  included, so it reads whole first. At a place with `emphasis`, only that place's. Kept in one
  function, `tonesNow`, used by compose, the card and the core's stepping.
- **Framing.** A place without `from` keeps the view's direction, so its places are seen alike. A
  place without a frame fits what it tones.
- **Places are tagged emphasis.** A place's emphasis is stored after the item's own, each with
  its place's number. Resolution, the report and the card need no new path. Overlaps between items
  count only the items' own, since a place's are shown one at a time.
- **0.9 viewers ignore `places`.** Every field is optional and unknown fields are skipped, so a
  layer stays valid for them. The capability report lists `features: ["places"]`.

**2. A pin at every placement.** An item's pin comes from its shapes when all of them are in one
part's frame and that part is placed more than once; or from what it names, when that is one part
placed several times; or from its places. Then it has a pin at each placement.
- One label, beside the first pin on the view in the order of the tree, as labels stay put.
- The layout merges an item's own pins that crowd into one. A count counts items, not pins.
- The layout check counts pins of an item as many as were laid out, and checks only the first for
  the focused item's.

**3. The protocol.** `focus` takes `place`; `focus.step {by, direction}` steps items through the
asking program's own layers, or places through the focused item's; `focus.context {context}` sets
the context for the person to see, not kept. A focus event says `place`, `places` and the place's
`title`; `placement` and `placements` repeat them, as 0.9 named them. Stepping where there is
nothing to step still answers, so no program waits for nothing. Pictures take `place`:
`GeoRenderOptions.focus_place`, `gcli render --place`, MCP's `render_view` and `open_in_viewer`.

**4. Disclosure: `show {overview, aside}`,** for a layer and, in place of its, an item.
- `overview`, while nothing is focused: `everything` (the default), `label`, or `pin`. Less than
  everything tones nothing and draws no shapes, meshes or values.
- `aside`, while another item is: `faded` (the default), `pin`, or `nothing`; never more than the
  overview.
- **Resolved once:** each item's is its own, else its layer's, settled after the whole document is
  read, as the layer's `show` may come after its items.
- **Built once:** marks are built with everything, whatever shows. Each stroke carries two bits,
  `kMarkHideIdle` and `kMarkHideAside`; both shaders leave such strokes off the view, so they can't
  be chosen either. A focus changes one uniform, never the marks, and meshes are hidden in the
  copy of the state the renderer is given. Compose skips the items' tones while nothing is focused,
  so nothing goes quiet for them.
- **A pin for each:** an item shown as a pin or a label has one even with no `label` or `anchor`,
  so it can be found and chosen. A label held back shows while the pointer is on its pin.
- **A focus with no marks** sets the mark focus to `kMarkFocusElsewhere`, so the others take their
  aside, and step back, though the focused item draws nothing of its own. Before, they stayed at
  full ink.

**5. Hover previews an item,** as its focus would show it, where the view is.
- **What hovers an item:** its pin or label, its marks or meshes, read from the same pixel as the
  surface under the pointer, so no second read; or its row in the Annotations list, through
  `geo_engine_hover_item(layer, item)`, which the Mac list and the page's call.
- **What it shows,** while nothing is focused: compose runs as if it were focused, with the quiet
  context: its tones and all of its marks, values and label, the rest as beside a focus. No
  camera, section or detail card. Recomposed when the item hovered changes, never per frame.
- **While an item is focused** the focus keeps its look; the hovered item's label shows. A preview
  of another, with the focus's context of glass or hidden, would swap what is shown as the pointer
  crosses the pins.
- **An item just left** while the pointer is on it doesn't show as focused again until the pointer
  leaves it, or a click on a focused pin would seem to do nothing.
- **`hover` says `{layer, item}`,** once per change: GeoEventHoverChanged with the JSON as its
  message and no node. Passing from an item to a part is said once, as the part. The welcome's
  `annotations.features` lists `hover`, and the item's row is lit in the list.

**6. Facts, groups and the list's search.**
- **`facts: [{key, value}]`,** 32 at most, keys 1 to 60 characters, values a string of 120 at most
  or a number, written as JSON writes it (whole numbers whole). A fact that breaks this is skipped
  with its reason; more than 32, or not a list, skips the item, as too many places do.
- **In the card,** under the body, a row each: the key muted on the left in half the width at most,
  the value on the right, each cut short with `…`. The row is the one programs' value rows use,
  moved into `gallery::Panel::value`, so the two can't drift apart.
- **Copy is a control the engine lays out,** a pill beside `FACTS` with target `GeoTargetDetail`
  0, so both surfaces draw it alike and route only its click; the text it copies, a line each with a
  tab between key and value, comes with the card (`Host::publishDetail`,
  `geo_engine_detail_facts`), since the engine can't reach a clipboard.
- **`group`,** 60 characters at most, a heading in the list. The engine settles the list's order
  once, as it reads the layer (`Layer::order`): items of no group first, then each group's, the
  groups in the order they first come, each in the document's. It lists them so, and `]` and `[`
  and the card's `N OF M` follow it, so the keys go down the list as it is seen. Without groups the
  order is the document's.
- **The search** is the list's own, at its top, apart from the parts': it keeps the items whose
  title, label, group or id has the text, in every layer, folded or not, with their headings.
  Return focuses each in turn. The list's JSON gains `group` and `label` for it.

## Consequences

- Layers made for 0.10 read in 0.9 without their places. An item whose tones are all in its places
  tones nothing there, so the reference asks for some of the item's own.
- Nothing is spent while no item has places: compose checks one flag per emphasis it already reads.
- The core's part placements moved to `annotate/focus` (`placementNodes`, `nodeBox`), so pictures
  and the live view frame a placement alike.
- A preview costs what a focus costs, once per change: compose stays within its budgets at a
  million parts (2 ms, 5 ms with glass), and on the page at 100,000 parts a preview lands within
  the frame it is asked in.
- Disclosure costs a flag test per stroke in the vertex shader and a comparison per pin and value
  in the layout; with the defaults nothing else changes, and the goldens are as they were.
