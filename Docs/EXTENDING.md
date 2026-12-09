# Extending GeometryView

How to build on GeometryView without changing it: what you can build, the pieces to build it from,
and how to check what you built. The decisions behind it are in
[ADR 0020](adr/0020-extensions.md) and, for version 2, [ADR 0023](adr/0023-extensions-v2.md).

**Status: preview.** The formats and the protocol may still change, until the first outside
extension has been built on them.

## What you can build

| | What it is | Reference |
|---|---|---|
| **An annotation layer** | A JSON document that says what to show on a model: parts and faces toned, shapes drawn, pins and labels, dimensions, and views to look from. Data, never code. | [api/annotations-1.md](api/annotations-1.md), [schema](api/annotations-1.schema.json) |
| **A program** | A program on this computer that drives the viewer: opens models, shows layers, moves the camera, hears picks and selections, and takes pictures. The protocol calls it a client. | [api/protocol-1.md](api/protocol-1.md) |
| **Commands and panels** | What a program gives the person to use: commands with keys, and panels of values, lists, toggles, choices and buttons. GeometryView draws them, in its own design. | [api/protocol-1.md](api/protocol-1.md#commands-and-panels) |
| **More, with version 2** | The model measured as drawn: boxes, faces' areas and kinds, meshes to colour, distances, the normal under a point. Colours, materials and colour maps of your own; lines, points, text and meshes drawn in them; your own HTML panels; and what hover lights, what a click selects and what the detail card shows, answered by your code in place of the viewer's. | [api/protocol-2.md](api/protocol-2.md) |
| **A package** | An extension the person adds from the Extensions page: JavaScript the viewer runs in a sandbox of its own, a program beside it, styles, or any of them. | [api/packages.md](api/packages.md), [schema](api/manifest-1.schema.json) |
| **A catalogue** | A list of packages at an address, which the person adds to the Extensions page to find and install them. | [api/catalogues.md](api/catalogues.md), [schema](api/catalogue-1.schema.json) |

With nothing given, GeometryView decides how everything looks, in every style, on every surface:
the browser, the iPhone, the Mac app, `gcli` and the pictures AI apps get. A layer says what to
show, and GeometryView how. A program or a package on version 2 may say how as well, with looks of
its own, where it asks to. Whatever it gives, the engine draws everything in 3D: no code of yours
runs as a frame is drawn.

## A layer, the quickest way in

Write a layer beside the model, under its name: `bracket.annotations.json` beside `bracket.step`.
Where the model's folder is connected in the Library, the Mac app, the browser and the iPhone show
it with the model, and again each time it changes. Elsewhere, open it or drop it over the model. AI
apps can pass one to `render_view` and `open_in_viewer`.

Others may sit beside it under the model's name, each a layer of its own:
`bracket.lint.annotations.json`, `bracket.measure.annotations.json`. A program can write its layer
there without touching the person's.

```json
{
  "schema": "geometryview.annotations/1",
  "id": "review",
  "title": "Review notes",
  "model": { "name": "bracket.step" },
  "items": [
    {
      "id": "n1",
      "title": "Check clearance",
      "label": "Clearance?",
      "tone": "caution",
      "emphasis": [{ "target": { "occurrence": ["#16", "#412"] }, "tone": "caution" }],
      "shapes": [{ "kind": "point", "at": [12.0, 40.5, 8.0] }]
    }
  ]
}
```

The layer's items are listed in the Structure card, under Annotations. Click one to focus it; `]`
and `[` step through them, and Esc leaves the focus.

A layer of many items reads better when each shows little until it is focused: give the layer
`"show": {"overview": "pin"}` and each item shows its pin alone until it is chosen. An item's
`places` list where `}` and `{` take the view, one at a time, each lighting what it gives. Numbers
an item states go in its `facts`, `[{"key": "Wall", "value": "1.8 mm"}]`, rows of its card that
Copy puts on the clipboard; its `group` lists it under a heading. A feature too small to judge in
its part's frame gets a detail view, `"view": {"detail": {"at": [x, y, z], "size": 4}}`: while the
item is focused, a corner of the view shows those 4 mm enlarged. All five are read from 0.10;
`annotations-1.md` has them under Items, Disclosure and Views.

Targets name parts as the file names them. A click tells you its occurrence's path, `pick`'s `path`
(below), and `gcli tree` and the protocol's `structure` list every part's. More layers to start
from, one for each kind of tool: [api/examples](api/examples).

## A program

The launcher, `npx geometryview`, serves the viewer and is the way in for programs. A program
connects with the token in `~/.geometryview/run.json`, which only your own programs can read. On a
Mac with the GeometryView app, 0.8 or later, the app is the viewer it drives.

**Node** (20 or later, no dependencies): `geometryview/client/index.mjs`
([source](../Launcher/client/index.mjs)).

```js
import { connect } from "geometryview/client/index.mjs";

const viewer = await connect({ client: { name: "my-tool", version: "1.0.0" } });
await viewer.request("open", { path: "/models/bracket.step" });
await viewer.request("layers.set", layer);
viewer.on("pick", (pick) => console.log(pick.name, pick.point));
await viewer.subscribe(["pick"]);
```

**Version 2** is version 1 and more: offer `[2, 1]`, and draw on the model and the view, colour
its parts, measure it, and answer hover, clicks and the card
([api/protocol-2.md](api/protocol-2.md)).

```js
const viewer = await connect({ protocols: [2, 1], client: { name: "my-tool", version: "1.0.0" } });
if (viewer.welcome.protocol.startsWith("2.")) {
  await viewer.request("appearance.set", { id: "hot", items: [{ target: { part: "#41" }, colour: "#d03030" }] });
  await viewer.request("draw.set", { id: "probe", look: { tone: "caution", width: 2 },
    items: [{ kind: "line", points: [[0, 0, 0], [40, 0, 0]] }, { kind: "text", at: [40, 0, 0], text: "40 mm" }] });
}
```

**Types:** [`client/index.d.mts`](../Launcher/client/index.d.mts) types the client, every method's
params and result, every event, the layer, and commands and panels, for TypeScript and for editors.

**Python** (3.9 or later, no dependencies):
[`client/python/geometryview_client.py`](../Launcher/client/python/geometryview_client.py).

## Your first extension, step by step

An extension the person adds is a package: a folder with a manifest. This one runs inside the
viewer, on every surface, and draws the model's size along each axis when its toolbar button is
pressed.

**1. The manifest,** `size/geometryview-extension.json` ([api/packages.md](api/packages.md)):

```json
{
  "schema": "geometryview.extension/1",
  "id": "com.example.size",
  "name": "Size",
  "publisher": "Example",
  "version": "0.1.0",
  "description": "The model's size along each axis, drawn on it.",
  "engines": { "geometryview": ">=0.11.0", "api": [2] },
  "inside": { "module": "size.mjs" },
  "contributes": { "commands": [{ "id": "size", "title": "Show the size", "toolbar": "scope" }] }
}
```

**2. The module,** `size/size.mjs`: one file that exports `activate(viewer)`. `viewer` is the client
a program gets from `connect()`, speaking version 2.

```js
export async function activate(viewer) {
  await viewer.request("commands.set", { commands: [{ id: "size", title: "Show the size", toolbar: "scope" }] });
  viewer.on("command", async ({ command }) => {
    if (command !== "size") return;
    const model = await viewer.request("describe").catch(() => null); // none open: nothing to draw
    if (!model) return;
    const { min, max } = model;
    const along = (axis) => {
      const to = [...min];
      to[axis] = max[axis];
      return [{ kind: "line", points: [min, to] },
              { kind: "text", at: to, text: `${(max[axis] - min[axis]).toFixed(1)} mm`, layout: "service" }];
    };
    await viewer.request("draw.set", { id: "size", look: { tone: "reference", width: 1.5 },
                                       items: [...along(0), ...along(1), ...along(2)] });
  });
}
```

**3. Add it, linked,** so the viewer reads it where it is as you change it:

```sh
geometryview extensions add ./size --link
geometryview                              # or reload the viewer, if it is open
```

Open a model and press the toolbar's new button. After a change to `size.mjs`, reload the viewer.
Without a launcher, the page's console runs one too: `geometryViewExtensions.start({id, name,
version, module})`, with `module` the file's text.

**4. Go further:**
- **A panel of its own:** an HTML page in the package, listed in `contributes.panels` and shown by
  `html.show {id}` ([api/protocol-2.md](api/protocol-2.md), "HTML panels").
- **Hover, clicks and the card:** list the points in `contributes.hooks`, ask for them with
  `hooks.set`, and answer `hook.hover` with `viewer.handle` ("Hooks").
- **The network:** list the origins in `permissions.network`; `fetch` reaches those alone.
- **A program beside it,** in any language: `outside` in the manifest, which the launcher starts
  and stops ([api/packages.md](api/packages.md), "Programs"). It connects as any program does, and
  the hub knows it by its package. One the person runs on a file now and then is a Run button:
  see the next section.
- **Its own settings:** `storage.get` and `storage.set`, kept by the viewer for it alone.

**5. Share it** from a catalogue: a JSON file at an address, listing the package's zip with its
SHA-256, and signed if you like ([api/catalogues.md](api/catalogues.md)). The person adds the
catalogue on the Extensions page, or with `geometryview extensions catalogue add <url>`, and
installs from it; the install sheet shows them what it asks for first.

## A checker with a Run button

A checker, a linter or an exporter is a program the person runs on the file open now. As a
package, it shows a **Run button** in the viewer's toolbar while a STEP file is open, before its
program runs; pressing it starts the program and hands it the command (0.12).

**The manifest** says what to run and when to offer it:

```json
{
  "schema": "geometryview.extension/1",
  "id": "com.example.check",
  "name": "Check",
  "publisher": "Example",
  "version": "1.0.0",
  "description": "Checks a design and marks what it finds.",
  "engines": { "geometryview": ">=0.12.0", "api": [2] },
  "outside": { "any": { "command": "node", "args": ["check.mjs"], "start": "asked" } },
  "permissions": { "files": ["open"] },
  "contributes": { "commands": [{ "id": "check", "title": "Check the design", "toolbar": "alert",
                                  "when": { "files": ["step"] } }] }
}
```

- **`start: "asked"`:** nothing runs until the person presses Run, or Start beside it.
- **`when`:** the button shows only while a file of those kinds, `step` or `stl`, is open.
- **`permissions.files: ["open"]`:** the program may read the files the person opens, as the
  install sheet tells them. Every package's program needs it, one added from a folder too; only a
  program the person starts themselves, outside any package, may read without it.
- **The command** is a file of the package, or `node`. A package of your own, added from a
  folder, may name a program on your `PATH` alone, such as `python3`: the launcher finds it as
  you add the package, and keeps and shows where. One from a catalogue may not: it carries what
  it runs.

**The program** declares the same command, and answers it: it reads the open file through the
viewer, wherever the person opened it from, and draws what it finds on the model. The package
carries the client: [`client/index.mjs`](../Launcher/client/index.mjs) is one file with no
dependencies, copied in beside `check.mjs`.

```js
import { connect } from "./geometryview-client.mjs"; // client/index.mjs, copied into the package

const viewer = await connect({ protocols: [2, 1], client: { name: "check", version: "1.0.0" } });
// Listening first: the press that started it arrives as soon as the command is declared, below.
viewer.on("command", async ({ command }) => {
  if (command !== "check") return;
  const { files } = await viewer.request("describe");
  const step = files.find((file) => file.kind === "step");
  if (!step) return;
  // The file's bytes, 4 MiB at a time at most.
  const chunks = [];
  for (let offset = 0, size = 1; offset < size;) {
    const read = await viewer.request("files.read", { document: step.document, offset, length: 4 << 20 });
    chunks.push(Buffer.from(read.bytes, "base64"));
    offset += chunks.at(-1).length;
    size = chunks.at(-1).length > 0 ? read.size : offset;
  }
  const findings = check(Buffer.concat(chunks)); // yours: [{ at: [x, y, z], text }]
  await viewer.request("draw.set", { id: "findings", look: { tone: "caution" },
    items: findings.map(({ at, text }) => ({ kind: "text", at, text, layout: "service" })) });
});
await viewer.request("commands.set", { commands: [{ id: "check", title: "Check the design", toolbar: "alert" }] });
```

**What the person sees:** the Run button, before anything runs, and its key once the program
does. Pressed, the program starts, and the command reaches it once it has declared it; if it
hasn't in 15 seconds, the viewer says why, from the program's state and log. The Programs view shows the program's state, with
Start or Stop, and so does its page on the Extensions page.

**Where it runs:** programs need the launcher, `npx geometryview`. The Mac app joins one by
itself, one that starts later too. Without one, the browser, the iPhone and the Mac app keep the
packages that run inside the viewer, and styles, themselves; a package with a program waits for a
launcher.

## The examples

[`Launcher/client/examples/`](../Launcher/client/examples), each a single file to read and copy
from:

| Example | What it shows |
|---|---|
| `review-pins.mjs` | **Review pins, saved beside the model.** "Pin the next click" (N) drops a pin where the person clicks, in the tone chosen in its panel; a line typed in the terminal becomes the newest pin's note; clicking a pin focuses it. The pins are the model's own layer, `<model>.annotations.json`, written whole each time, which the Mac app follows and the program reads again next time. |
| `measure.mjs` | **A measuring tool built on picks.** "Measure" (M), then two clicks: the distance is drawn on the model as a dimension, and its parts along x, y and z are shown in its panel. |
| `mark-picks.mjs`, `mark_picks.py` | Each part clicked becomes an item of the program's layer, in Node and in Python. |

They are tested as a person runs them, against a launcher and a page
([`Launcher/test/examples.test.mjs`](../Launcher/test/examples.test.mjs)).

**Packages,** in [`Docs/api/examples/extensions/`](api/examples/extensions), both in GeometryView's
own catalogue:

| Example | What it shows |
|---|---|
| `simulation` | **A simulation viewer, inside the viewer.** Heat over a plate under the model: a mesh of its own coloured through a colour map, with a legend; time steps that send only the values; its controls in an HTML panel. Built on `api/2` alone. |
| `styles` | **Two styles, as data:** a package that runs nothing. |

## Checking a layer or drawings

`gcli annotate-check` holds a layer, or a program's drawings, to what GeometryView holds its own
layers to, in every picture its users might see it in. `geometryview annotate-check` runs the same.

```sh
geometryview annotate-check review.annotations.json bracket.step --golden approved/
geometryview annotate-check bracket.step --drawings findings.json --golden approved/
```

**Drawings** (`--drawings FILE`) are a JSON list of `draw.set` params, as a program sends them
([protocol-2.md](api/protocol-2.md), "Drawing"), or one alone. With them the layer may be left out;
given both, the drawings are drawn over the layer, as the viewer draws them. Their fixed text,
their service text and their dimensions' values are checked as a layer's labels are:
- **Fixed text** lies just where it was put, so it fails the layout check where it lies over
  another, over the view cube or scale bar, or off the view: on the view, wholly off it too, as at
  a phone's width. Pins keep clear of it: one under it is left out, as one under the cube is.
- **Their dimensions** fail it where two arrows cross in a line too short for them, where a value
  lies between its line and what it measures, or where a value lies over a line or the model's
  outline. Labels fail it where they lie over a line. Labels and values keep clear of drawings'
  dimensions' lines; drawings' other lines are only checked.
- **Their reports** fail the run where an item's frame didn't resolve, an item was skipped as it
  was read, or a text has characters drawn as `?`.
- `--focus` focuses a layer's items, so it needs a layer.

**It needs GeometryView's native engine,** on a Mac with Apple silicon and macOS 26. Each release
carries it, signed and notarized, as `geometryview-native-mac.zip`. The launcher looks for it in
`~/.geometryview/native`, and uses it only if it is the launcher's own version:

```sh
curl -fL https://github.com/atharvaaalok/geometryview/releases/download/v0.16.0/geometryview-native-mac.zip -o /tmp/geometryview-native.zip
ditto -x -k /tmp/geometryview-native.zip ~/.geometryview
```

Without it, `geometryview annotate-check` prints that command for its own version. A build from
source (`cmake --build --preset release`; see [BUILDING.md](BUILDING.md)) works too, as does
`GEOMETRYVIEW_NATIVE_DIR` set to the folder of a built `gcli`. With the engine there, the AI tools'
pictures on that Mac come from it as well, and `view_folder` works through `npx`.

The model is a STEP or STL file, imported for the run, or a cache file. It draws the layer in a
matrix of views, then checks each picture:

| Check | Fails when |
|---|---|
| **Targets** | A target is missing, ambiguous, stale or unsupported; something in the layer was skipped as it was read; a label has characters drawn as `?`; the layer was made for another version of the model. For drawings, as their reports say (above). Checked once, for the layer and the drawings. |
| **Layout** | A pin, label, count or drawing's text lies over another, or over the view cube or scale bar; one is off the view; a leader crosses another, or crosses anything but its own pin and label; a pin on the view is neither drawn nor counted; a dimension's value whose line's middle is on the view finds no room. A label lies over a line; for drawings' dimensions, as above. |
| **Steadiness** | Turning the view round once, a degree a frame, as a person turns it: a label goes back where it was within 10 frames, or moves more than 4 times; or a frame of the turn fails the layout check. The focused label never hides, so it moves where it must; it may never go back and forth. |
| **Focus** | A focused item's pin isn't drawn alone, with its label; one of its own dimensions' values is left out; or under three quarters of what it names is on the view. |
| **Approved** | With `--golden`, the picture looks different from the approved one, or its labels are laid out differently. |

**The matrix**, each flag a comma-separated list:

| Flag | Default | |
|---|---|---|
| `--directions` | `iso,back` | `iso`, `back`, `front`, `side`, `top`, or `azimuth:elevation` in degrees |
| `--styles` | `all` | `illustration`, `metal`, `clay`, `blueprint`, `technical`, `studio` |
| `--projections` | `ortho,perspective` | |
| `--sizes` | `960x600,390x844` | In points: a window, and a phone |
| `--ratios` | `1,2` | Pixels a point |
| `--focus` | `12` | Items focused, each at every size: the first N, `all`, `none`, or ids |
| `--context` | `quiet` | What a focus shows the rest as: `quiet`, `glass` or `hidden` |

Also `--colour` (`material`, `parts`, `mono`, `file`), and `--plain` to leave out the view cube and
scale bar, which the live view shows.

**Approving.** `--golden DIR --approve` keeps each picture in `DIR`, and its labels' layout in
`DIR/approved.json`, one line a picture; look at them first. Later runs with `--golden DIR` compare
with them:
- **A picture** may differ by a mean of under one level a channel, and in under half a percent of
  its pixels by more than 12 levels, which allows for one GPU against another.
- **Its labels must be laid out exactly as approved.** A label changed by a few letters changes too
  few pixels to fail the picture alone; the layout's hash, which is the same natively and in
  WebAssembly, catches it.
- **`--layouts-only`** keeps and compares the layouts alone: the pictures, on paper with a grain,
  are about 250 KB each. GeometryView's own checks keep these
  ([`Tests/golden/annotate-check`](../Tests/golden/annotate-check)), for two layers, and for a
  program's drawings alone and over a layer
  ([`probe.drawings.json`](../Tests/data/annotate/probe.drawings.json)).

**What it writes.** Every picture goes to `--out DIR` (a folder in the temporary folder unless
given), and beside each that failed against its approved picture, `<name>.diff.png`: the approved
picture faint, what changed in red. It prints a line a picture and a summary; `--json` prints one
JSON object instead, with every picture's measures and the drawings' reports. It exits 0 when everything passed, 1 when
something failed, and 2 for a usage error.

**Cost.** The default matrix with a layer of four items, each focused, is 104 pictures: about
4 seconds on an M4 Max. A layer of 200 pins takes about as long.

**From C:** pictures measure their labels when `GeoRenderOptions.check_layout` asks
(`GeoLayoutCheckLayout`, or `GeoLayoutCheckSteadiness` for the turn too), in
`GeoThumbnail.layout_report`:

```json
{"labels": 5, "pins": 5, "counts": 0, "values": 2, "hash": "4dbb737deaf487dd", "overlaps": 0,
 "outside": 0, "crossings": 0, "missing": 0, "stray": 0, "crowded": 0, "crossedArrows": 0,
 "valuesInside": 0,
 "steadiness": {"frames": 360, "mostMoves": 3, "focusMoves": 0, "backAndForth": 0, "unclean": 0},
 "focus": {"pinned": true, "shown": true, "onView": 1.000, "valuesLeftOut": 0, "seen": true},
 "valuesOverStrokes": 0, "labelsOverStrokes": 0, "valuesOverOutline": 0}
```

`missing` counts pins left out; `values` the dimensions' values drawn, and `crowded` those whose
line's middle is on the view that found no room. `crossedArrows` and `valuesInside` count drawings'
dimensions as above. The last three are measured on the picture's pixels: values over a line or the
model's outline, and labels over a line. `gcli render --check-layout` prints it with the
picture's report.

## Making a layer read well

- **Keep labels short:** a word or a number. The title and the body are for the detail card.
- **Tones are levels, not colours.** `critical` and `caution` for what needs attention, `note` and
  `accent` for the rest, `partner` for what goes with a focused item, `reference` for datums and
  measurements.
- **Name what the file names.** Paths of source ids survive renaming; names are a fallback.
- **Give a view** to an item that is hard to see: a `frame`, a direction, a section.
- **Fill in `model`**, with the hash `describe` gives, so a later version of the file is shown
  with a warning instead of silently wrong.
- **Run `annotate-check`** before you ship, and keep its approved pictures with your code.

## Where everything is

| What | Where |
|---|---|
| Annotation layers: the reference and the schema | [api/annotations-1.md](api/annotations-1.md), [api/annotations-1.schema.json](api/annotations-1.schema.json) |
| Example layers, one for each kind of tool | [api/examples](api/examples) |
| The protocol: methods, events, commands and panels, limits | [api/protocol-1.md](api/protocol-1.md) |
| Version 2: the scene, appearances, drawings, hooks, HTML panels, extensions inside the viewer | [api/protocol-2.md](api/protocol-2.md) |
| What a viewer says it can do, when a program connects | [api/welcome-1.schema.json](api/welcome-1.schema.json) |
| Packages: the manifest, programs, storage | [api/packages.md](api/packages.md), [api/manifest-1.schema.json](api/manifest-1.schema.json) |
| Catalogues, signing, the Extensions page | [api/catalogues.md](api/catalogues.md), [api/catalogue-1.schema.json](api/catalogue-1.schema.json) |
| Every extension GeometryView lists, and listing yours | [geometryview.github.io/extensions](https://geometryview.github.io/extensions/), [geometryview/catalogue](https://github.com/geometryview/catalogue) |
| Links to a model and its layers, the viewer embedded in your site's pages, and serving it | [api/links.md](api/links.md) |
| Styles | [api/style-1.schema.json](api/style-1.schema.json) |
| Example packages | [api/examples/extensions](api/examples/extensions) |
| The Node client and its types | [Launcher/client](../Launcher/client) |
| The Python client | [Launcher/client/python](../Launcher/client/python) |
| Example programs | [Launcher/client/examples](../Launcher/client/examples) |
| The checker | `gcli annotate-check`, [Tools/gcli/annotate_check.mm](../Tools/gcli/annotate_check.mm) |
| Why it is built this way | [ADR 0020](adr/0020-extensions.md), [ADR 0023](adr/0023-extensions-v2.md), [ADR 0024](adr/0024-links-and-embedding.md), [ADR 0025](adr/0025-the-card-folds.md) |
