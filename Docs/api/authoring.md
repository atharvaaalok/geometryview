# Building on GeometryView

How to extend GeometryView without changing it: what you can build, the pieces to build it from,
and how to check what you built. The decisions behind it are in ADR 0020.

**Status: preview.** The formats and the protocol may still change, until the first outside
extension has been built on them.

## What you can build

| | What it is | Reference |
|---|---|---|
| **An annotation layer** | A JSON document that says what to show on a model: parts and faces toned, shapes drawn, pins and labels, dimensions, and views to look from. Data, never code. | [annotations-1.md](annotations-1.md), [schema](annotations-1.schema.json) |
| **A client** | A program on this computer that drives the viewer: opens models, shows layers, moves the camera, hears picks and selections, and takes pictures. | [protocol-1.md](protocol-1.md) |
| **Commands and panels** | What a client gives the person to use: commands with keys, and panels of values, lists, toggles, choices and buttons. GeometryView draws them, in its own design. | [protocol-1.md](protocol-1.md#commands-and-panels) |

GeometryView decides how everything looks, in every style, on every surface: the browser, the
iPhone, the Mac app, `gcli` and the pictures AI apps get. A layer or a client says what, never how.
There is no way to give colours, fonts or HTML, and no code of yours runs in the viewer.

## A layer, the quickest way in

Write a layer beside the model, under its name: `bracket.annotations.json` beside `bracket.step`.
The Mac app shows it with the model, and again each time it changes. In the browser, open or drop it
over the model.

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

Targets name parts as the file names them. A click tells you its occurrence's path, `pick`'s
`path` (below), and `gcli tree` and the protocol's `structure` list every part's.

## A client

The launcher, `npx geometryview`, serves the viewer and is the way in for programs. A client
connects with the token in `~/.geometryview/run.json`, which only your own programs can read.

**Node** (20 or later, no dependencies): `geometryview/client/index.mjs`.

```js
import { connect } from "geometryview/client/index.mjs";

const viewer = await connect({ client: { name: "my-tool", version: "1.0.0" } });
await viewer.request("open", { path: "/models/bracket.step" });
await viewer.request("layers.set", layer);
viewer.on("pick", (pick) => console.log(pick.name, pick.point));
await viewer.subscribe(["pick"]);
```

**Types:** `client/index.d.mts` types the client, every method's params and result, every event,
the layer, and commands and panels, for TypeScript and for editors.

**Python** (3.9 or later, no dependencies): `client/python/geometryview_client.py`.

## The examples

`Launcher/client/examples/`, each a single file to read and copy from:

| Example | What it shows |
|---|---|
| `review-pins.mjs` | **Review pins, saved beside the model.** "Pin the next click" (P) drops a pin where the person clicks, in the tone chosen in its panel; a line typed in the terminal becomes the newest pin's note; clicking a pin focuses it. The pins are the model's own layer, `<model>.annotations.json`, written whole each time, which the Mac app follows and the program reads again next time. |
| `measure.mjs` | **A measuring tool built on picks.** "Measure" (M), then two clicks: the distance is drawn on the model as a dimension, and its parts along x, y and z are shown in its panel. |
| `mark-picks.mjs`, `mark_picks.py` | Each part clicked becomes an item of the program's layer, in Node and in Python. |

They are tested as a person runs them, against a launcher and a page (`Launcher/test/examples.test.mjs`).

## Checking a layer

`gcli annotate-check` holds a layer to what GeometryView holds its own to, in every picture its
users might see it in. `geometryview annotate-check` runs it with the launcher's own engine.

```sh
geometryview annotate-check review.annotations.json bracket.step --golden approved/
```

The model is a STEP or STL file, imported for the run, or a cache file. It draws the layer in a
matrix of views, then checks each picture:

| Check | Fails when |
|---|---|
| **Targets** | A target is missing, ambiguous, stale or unsupported; something in the layer was skipped as it was read; a label has characters drawn as `?`; the layer was made for another version of the model. Checked once, for the layer. |
| **Layout** | A pin, label or count lies over another, or over the view cube or scale bar; one is off the view; a leader crosses another, or crosses anything but its own pin and label; a pin on the view is neither drawn nor counted. |
| **Steadiness** | Turning the view round once, a degree a frame, as a person turns it: a label goes back where it was within 10 frames, or moves more than 4 times; or a frame of the turn fails the layout check. The focused label never hides, so it moves where it must; it may never go back and forth. |
| **Focus** | A focused item's pin isn't drawn alone, with its label; or under three quarters of what it names is on the view. |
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
  are large. GeometryView's own checks keep these (`Tests/golden/annotate-check`).

**What it writes.** Every picture goes to `--out DIR` (a folder in the temporary folder unless
given), and beside each that failed against its approved picture, `<name>.diff.png`: the approved
picture faint, what changed in red. It prints a line a picture and a summary; `--json` prints one
JSON object instead, with every picture's measures. It exits 0 when everything passed, 1 when
something failed, and 2 for a usage error.

**Cost.** 106 pictures, the default matrix with a layer of five items, take about 8 seconds on an
M4 Max.

**From C:** pictures measure their labels when `GeoRenderOptions.check_layout` asks
(`GeoLayoutCheckLayout`, or `GeoLayoutCheckSteadiness` for the turn too), in
`GeoThumbnail.layout_report`:

```json
{"labels": 5, "pins": 5, "counts": 0, "hash": "4dbb737deaf487dd", "overlaps": 0, "outside": 0,
 "crossings": 0, "missing": 0, "stray": 0,
 "steadiness": {"frames": 360, "mostMoves": 3, "focusMoves": 0, "backAndForth": 0, "unclean": 0},
 "focus": {"pinned": true, "shown": true, "onView": 1.000, "seen": true}}
```

`gcli render --check-layout` prints it with the picture's report.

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
