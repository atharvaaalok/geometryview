# ADR 0023: Extensions, version 2: capabilities, hooks, two runtimes, the kit and catalogues

Status: **proposed, a draft for discussion** (2026-12-06). Nothing here is built until it is
accepted. Outlines of the reference are in `Docs/api/drafts/`: `extensions-2.md`,
`manifest-1.schema.json` and `catalogue-1.schema.json`. Once accepted, it replaces ADR 0020's decisions 3 ("what, never how"), 12, 13 and 14, and
moves ADR 0022's features into the kit (decision 6).

## Context

ADR 0020 let extensions in on one rule: **an extension says what, GeometryView decides how.** A layer
names parts, tones and shapes; GeometryView chooses colours, line patterns, label places, what hover
does and how a focus shows the rest. That kept every surface alike and every picture testable, and it
worked for the first extension, a geometry linter.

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
- **Security:** local only, a token per run, the Mac app's sandbox, network only in its service.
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
test of the capabilities: if the capabilities can't build it, they widen; the request itself does not
become a feature.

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
- **Three late answers in a row** turn the hook off for the session, and the Extensions page says so.

**One owner a hook point, in the person's order.** The Extensions page lists enabled extensions in
an order the person can change; the first that registers for a hook point owns it. A hook may answer
`default` to pass, and the next in order is asked.

### 4. Two runtimes

**Outside: programs, as now.** Any language, on a desktop, through the launcher. New: the launcher
starts them (decision 7), and they may register hooks.

**Inside: sandboxed JavaScript, and WebAssembly it loads.**

| Surface | Where it runs | Network |
|---|---|---|
| The page, and the iPhone shell (the page in WKWebView) | A dedicated Worker per extension: no DOM, no access to the page's state but through the API | None by itself (`connect-src 'none'`); `fetch` is the host's, which allows only the origins the manifest lists. The iPhone shell is offline: none |
| The Mac app | See below | Only through the network service, which checks the manifest's origins |
| `gcli` and the MCP tools' pictures | No extension code runs. What extensions have drawn and coloured is state in the core, and a picture of what the person sees includes it | — |

**On the Mac, two ways, to be settled by a spike** (start cost, memory, a message's round trip, and
what the sandbox allows):
- **(a) JavaScriptCore in an XPC service of its own,** sandboxed, without network: one service for
  all extensions, a `JSContext` each. Small and fast, but a second JavaScript host to keep alike with
  the page's.
- **(b) A hidden WKWebView running the page's extension host,** so every surface runs the same code.
  WebKit puts it in processes of its own; it needs no network entitlement while it loads nothing
  remote, since fetches go to the app's network service.

The draft prefers **(b)**, for one host everywhere, unless the spike finds it slow to start or heavy.

**One program, either runtime.** The client libraries (Node, Python) and the inside runtime's library
offer the same calls. A program that uses only the API, and the network as its manifest allows, runs
in either; one that reads files or starts processes runs outside.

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
- **Panels are chrome:** they are not in pictures, and nothing anchored to the model is drawn in them.
  What belongs on the model is drawn by the engine (decision 2).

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

**It stays native code,** in `Engine/annotate`, as now: its layouts must agree to the bit natively
and in WebAssembly, and it runs on every surface, `gcli` included, where no extension code runs. What
changes is that it sits on the capability layer and its hook points, as an extension would, rather
than inside the core's decisions. Rewriting it in JavaScript would prove the API harder, but cost the
bit-identical layouts and the pictures; the draft keeps it native, and proves the API with the worked
examples instead (below).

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
packages in the browser's own storage.

**Local programs without a package:** `geometryview programs add <description.json>`, `list`,
`remove`, as planned for 0.11; a description is a manifest with `outside` alone.

**The launcher starts them:** when the person enables one, or opens a model, as its manifest asks;
with `GEOMETRYVIEW_PROGRAM` naming it, and the token in its environment, so it needn't read
`run.json`. It stops them when the launcher stops.

**The login item:** `geometryview service on|off|status` keeps a launcher running for the person,
as a LaunchAgent on the Mac, so programs and the Mac app find one. Off by default.

### 8. Catalogues and the Extensions page

**A catalogue** is one JSON file (`catalogue-1.schema.json`) at a URL, usually a GitHub repository's
raw file: a list of entries, each a package's manifest summary, its versions, and per platform a URL,
SHA-256 and size.
- **The default catalogue** is `geometryview-catalogue.json` at the root of this repository, with
  GeometryView's examples and, once it publishes, the linter.
- **The person may add others** by URL. Each is marked "Not checked by GeometryView", on its
  entries too.

**The Extensions page,** in every viewer: search across the catalogues; Installed, with enable,
disable, order, settings, update and uninstall; an entry's page with its description, publisher,
version, permissions and catalogue.

**Installing takes the person's click,** on a sheet that lists the permissions:
- the launcher downloads the package, checks its SHA-256 and size, and unpacks it into the folder,
  refusing links, absolute paths and `..`;
- a package's signature, when it has one, is shown with its publisher;
- nothing runs until the sheet's Install.

**AI apps may propose,** never install: MCP's `search_extensions` finds, `install_extension` shows the
sheet in the viewer and answers once the person chose. `list_programs` and `start_program` cover
programs.

### 9. Performance and safety

- **Zero cost while nothing is enabled:** no Worker, no service, no hook asked, no event made, as
  version 1's events are made only while asked for. The kit costs what layers cost today.
- **Budgets:** a hook's deadlines (decision 3); an inside extension's memory (256 MB on desktops,
  64 MB on the iPhone) and CPU (a Worker busy for 5 s on end is stopped, and the person told).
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
- **Code fetched without the person's click,** and packages whose checksum doesn't match.
- **Network access for the Mac app itself.** Still only in its service.
- **Domain concepts in the core:** rules, lint levels, simulation units, review workflows.

### 11. Versions and migration

- **`api/1` stays,** spoken beside `api/2`; the handshake picks. Its clients keep working.
- **`geometryview.annotations/1` stays,** read by the kit. A version 2 of the layer format is not
  needed for any of this.
- **The capability report lists groups and hook points,** so an extension uses what a viewer offers.

## Worked examples: do the capabilities suffice?

**The linter's four paused asks (briefs 06 to 08),** built as the linter's own code:
- **Place-specific shapes:** the linter draws each place's shapes when its own focus reaches that
  place, through Drawing, and clears them after. No core feature.
- **A "light" hover:** the `hover` hook answers "light these occurrences, in this colour at 30%".
- **Phantom meshes (another position of a part):** a mesh with opacity 0.35, dashed edges and
  `hide: faint`, through Drawing.
- **Dimension stand-offs:** lines and text placed by the linter with offsets in points, using the
  label service for the value if it likes.

**A simulation viewer:** per-vertex scalars on parts through a colour map with a legend (Appearance);
time steps by sending the next field, batched by frame; its controls as an HTML panel. Deforming the
mesh by a displacement field is **not** covered: an open question.

**Review pins and measure,** today's examples: unchanged on `api/1`, and on `api/2` with their own
pin looks if they want them.

## Milestones

| | Milestone | Brings |
|---|---|---|
| X0 | This ADR, and its drafts in `Docs/api/drafts/` made the reference | |
| X1 | The kit split: the annotate code onto a capability layer and hook points, no visible change | Proves the split |
| X2 | `api/2` Appearance and Drawing with explicit looks; colour maps and a legend | The linter's asks, outside |
| X3 | Hooks, from outside | |
| X4 | The inside runtime on the page and the iPhone (Worker), permissions | |
| X5 | The Mac runtime, after the spike | |
| X6 | HTML panels | |
| X7 | Packages, programs started from the viewer, the login item | |
| X8 | Catalogues, the Extensions page, MCP | The VS Code-like experience |
| X9 | The default catalogue: GeometryView's examples; the linter once it publishes | |

Each lands on Metal and WebGPU, the Mac app and the page (and with it the iPhone), `gcli` and MCP
together, as ADR 0020's milestones did.

## Open questions for the person

1. **The kit: native, as proposed, or rewritten as a JavaScript extension?** Native keeps layouts and
   pictures identical everywhere; JavaScript would prove the API on the largest extension there is.
2. **The Mac runtime: (a) JavaScriptCore in a service, or (b) a hidden WKWebView?** The spike decides
   unless you have a preference.
3. **Extensions on the hosted site:** inside-only packages installed into the browser from
   catalogues, from the start, or desktops first?
4. **Styles as extensions:** may an extension add a style to the person's list (as VS Code themes do)?
5. **Deformation:** should Appearance move vertices by a displacement field (simulation), or leave
   that to meshes an extension draws?
6. **Hook order:** the person's order on the Extensions page, as proposed, or the first to register?

## Consequences

- **Extensions can make GeometryView theirs,** within the sandbox, on every surface.
- **The core stops growing a review tool's policy.** ADR 0022's features stay, in the kit.
- **More to test:** explicit looks across styles, hooks' deadlines, two runtimes, installs. Each
  milestone adds its goldens and end-to-end tests, as ADR 0020's did.
- **More to keep safe:** a code sandbox and a download path. Both get their own review before they
  ship, and safe mode is there from the first.
