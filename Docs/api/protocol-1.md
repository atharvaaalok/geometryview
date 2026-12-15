# The GeometryView protocol, version 1

`geometryview.api/1`: how a program on this computer drives a viewer. ADR 0020 gives the reasons.

**Status: preview.** It stays a preview until the first outside extension has been built on it.
The capability report (`welcome-1.schema.json`) says what a viewer offers, so clients can be written
against it.

**Clients ready to use:**
- **Node** 20 or later: `Launcher/client/index.mjs`, in the npm package as
  `geometryview/client/index.mjs`. No dependencies.
- **Python** 3.9 or later: `Launcher/client/python/geometryview_client.py`. Standard library only.
- **Types:** `Launcher/client/index.d.mts`: every method's params and result, every event, layers,
  commands and panels.
- **Examples:** `Launcher/client/examples/`:
  - `review-pins.mjs` pins questions where you click and keeps them beside the model;
  - `measure.mjs` measures between two clicks;
  - `mark-picks.mjs` and `mark_picks.py` turn each part you click into an item of a layer.
- **The guide**, and checking a layer with `annotate-check`: [EXTENDING.md](../EXTENDING.md).

## Who may connect

A client is a program the person runs. It is trusted as the person is, since it could read the
model's file itself.

**The gate is a token that only the person's own programs can read:**
- **The folder:** a launcher that holds the preferred port (47700, or `GEOMETRYVIEW_PORT`) writes
  `~/.geometryview/run.json` when it starts. The folder is 0700 and the file 0600.
  `GEOMETRYVIEW_HOME` names another folder.
- **The file** holds `{port, token, pid, version}`, and goes when that launcher stops.
- **A launcher that finds the port taken** writes nothing. Clients reach the launcher on the
  preferred port.
- **Its viewer, on a spare port, runs no extensions** (0.15): its Extensions page, each page as it
  connects, and the AI app's tools for extensions and programs say so, and why: another
  GeometryView, named by its process and address, or another program. The page's calls for its
  Extensions page are answered `-32005` with that. To use extensions, quit the other and start
  this one again, or open the other's address.
- **The token** is random, made anew each run, and separate from the page's token.

**The connection:**
- A client connects to `ws://127.0.0.1:<port>/client`, and presents the token in `hello`.
- **A request with an `Origin` header is refused.** Every browser sends one, so no web page can
  connect, whatever it knows.
- The `Host` must name the loopback address, as for every request the launcher answers.
- Nothing listens on any address but 127.0.0.1.
- A first message that is not `hello` with the right token is answered with `-32001`, and the
  connection closes.

**Where clients can't run:** the iPhone shell and the hosted site run no launcher, so they have no
clients. They take layers as files.

**On the Mac:** the Mac app is a viewer behind the launcher, as the page is. Clients see no
difference, except where this section says.
- **How it joins:**
  - By itself (0.12): once the person opens a file in the app, or its Extensions page, it joins
    the launcher running on this computer, and any that starts later: its network service watches
    run.json. Without one it says nothing, and serves its own extensions.
  - When a client opens a file in the app and the app hasn't joined, the launcher opens
    `geometryview://connect` with it.
  - The app's network service then connects to `ws://127.0.0.1:<port>/viewer`, and says `hello`
    with `viewer: {surface: "mac", version}`, the app's version, and a `challenge`: 32 random bytes in hex. The launcher answers
    with `proof`, HMAC-SHA256 under run.json's token of `launcher:<challenge>` in hex, and a
    `challenge` of its own. Only if the proof is right does the service say `hello` again, with its
    own `proof`, of `viewer:<the launcher's challenge>`; then the launcher answers as it answers a
    client. The token itself is never sent. An app from before this says `hello` with the token,
    which the launcher still takes; this app, meeting a launcher from before it, doesn't join, and
    says to update the launcher.
  - Each extension's session the service relays to the hub gets the token in its `hello` only if
    it says it is one (`inside`).
  - The service reads nothing but `~/.geometryview/run.json` (ADR 0020, decision 11). The importer
    and the OCCT workers, which parse files, stay offline: the app's helper service starts them, in
    a sandbox with no network (ADR 0023, X5, which gave the app the network for WebKit).
- **Files reach the app as the person's do.** The launcher tells the app to expect the file, opens
  it with the app, which grants the app's sandbox the file, and answers `open` once the file is in.
- **Pictures:**
  - With no view, the app pictures what the person sees.
  - Any other view is drawn by gcli, as the MCP tools draw it on a Mac. That needs one file open,
    and gcli built; otherwise `-32005`.
- **The capability report** gives `surface: "mac"` while the app is the viewer, and the app's
  version: an app older than the launcher is offered only what it does
  ([protocol-2.md](protocol-2.md), "The handshake").
- **Where only a page can be a viewer:** on the iPhone, on the hosted site, and wherever there is no
  app.

**The person sees who is connected.** The page and the Mac app list each connected program beside
the file's name, at the top left, with Disconnect. The list shows with no file open too.

## Messages

**JSON-RPC 2.0:**
- one message per WebSocket text frame, UTF-8, 16 MB at most;
- requests carry `id`, `method` and `params` (an object);
- answers carry `result` or `error`;
- events are notifications, with no `id`.

**Units:**
- Lengths are in millimetres, in the files' frame.
- Points on the view are in points from its top left.
- A tree node is `{document, node}`, its index among the open files and in that file's tree.
  Where the file has ids, a node also carries `path`, its address: the file's ids from the root
  (`["#12", "#340", "#355"]`). That is the `occurrence` target annotation layers name it by.

### The handshake

The client's first message:

```json
{ "jsonrpc": "2.0", "id": 1, "method": "hello",
  "params": { "token": "…", "protocols": [1], "client": { "name": "glint", "version": "0.4.0" } } }
```

**The answer is the capability report** (`welcome-1.schema.json`; `examples/welcome.json`):
- the protocol version chosen, and the viewer's version and surface: `browser`, `mac` or `iphone`;
- the schemas it reads;
- the shape kinds, target forms, tones and contexts it knows;
- its methods and events: those this session is offered, and no others (an extension inside the
  viewer, say, has no `open` and no `commands.list` or `commands.run`);
- its limits.

A client uses only what the report lists. A viewer that speaks none of the versions offered answers
`-32005`, with `data: {protocols}`, the versions it speaks.

### Methods

| Method | Params | Result |
|---|---|---|
| `open` | `{path, add, where}` | The model's description, as `describe`. `where` is `app` or `browser`. Unless it is given, the file opens where the viewer connected is; with none connected, in the Mac app on a Mac that has one with its network service (0.8 or later), else in the browser, which is opened. `-32005` if the app was asked for and can't be driven. |
| `describe` | `{}` | `{names, assemblies, parts, bodies, faces, triangles, min, max, files: [{document, name, kind?, bytes, hash, path?}], style, projection, focus}`. `document` is the file's place among those opened, as picks and the scene's queries name it; `kind`, `step` or `stl`, by its name. `hash` is the cache's XXH3-128 of the file's contents, as layers' `model.hash` names it. `path` is the file's on this computer, where the viewer has one, as the `model` event's. `style`, `projection` and `focus` (1.3) are the state a program starts in: the look, as the `style` event gives it; `orthographic` or `perspective`, as `camera.get` gives it; and the focus, as the `focus` event would give it now, or `{}`. A viewer before 0.15 gives none of the three. |
| `structure` | `{filter, max, document}` | `{count, rows: [{document, node, parent, kind, name, path}]}`. Rows whose names contain `filter`, up to `max` (10,000 unless given). `count` is how many match. |
| `layers.set` | A whole layer document (`geometryview.annotations/1`) | The resolution report (annotations-1.md, "The report") |
| `layers.patch` | `{id, items: {set: [items], remove: [ids]}}` | The report. Items in `set` replace those with their id, or are added; the rest stay. |
| `layers.clear` | `{id}`, or `{}` for all of this session's | `{}` |
| `layers.list` | `{}` | `{layers: [{id, title, shown, resolved, items}]}`, this session's |
| `focus` | `{layer, item, place}`, or `{}` to leave. `place` (0.10), from 1, frames that place at once; 0 or none, the whole item. | `{layer, item}`, with `place` and `places` once at a place, and the place's `title` if it gives one. `placement` and `placements` repeat them, as 0.9 named them. `-32602` for a place the item hasn't. |
| `focus.step` | `{by, direction}` (0.10): `by` is `item` (the default) or `place`, `direction` 1 (the default) or -1 | As `focus`'s, or `{}` with nothing to focus. Items go through this session's layers that are shown and resolved, in order, wrapping round, as `]` and `[` do through all of them (the same rules everywhere: Tests/data/focus-step.json); places through the focused item's, as `}` and `{` do. An item with one place, or none, answers as it is. |
| `focus.context` | `{context}` (0.10): `quiet`, `glass` or `hidden` | `{}`. How a focus shows the rest, shown at once but not kept: the choice the person saved in the Annotations card stays theirs. |
| `camera.get` | `{}` | `{eye, target, up, projection, height, fov, viewport: {width, height}, clear: {left, top, right, bottom}}`. `height` is the view's height at the target, `fov` is in degrees, and `clear` is what the cards leave clear, in points. |
| `camera.set` | Any of `eye`, `target`, `up`, `height`, `fov`, `projection` (`orthographic` or `perspective`), and `fly` | `{}`. The rest stay. Projection alone keeps the target as large. |
| `camera.frame` | `{box: {min, max}, from, fly}` | `{}`. Frames the box in the clear area, looking from `from` (a direction toward the eye) if given. |
| `section` | `{planes: [{point, normal}]}`, up to six; `[]` for none | `{}`. Each plane removes the side its normal points to. |
| `picture` | `{}`, or a view as MCP's `render_view` takes it (`view`, `azimuth`, `elevation`, `perspective`, `style`, `colour`, `isolate`, `section`, `planes`, `triangles`, `width`, `height`), with `layer` and `focus` naming this session's layer and item | `{png, width, height}`, the PNG in base64. With no view, exactly what the person sees, without the view cube. A view is checked as `render_view` checks it: sizes from 16 to 8,192, `section` as `[{axis, at}]`, up to six `planes`. It is drawn apart from the person's view, never in it, by gcli, the native engine, with this session's drawings and appearances: that needs one file open, opened by its path, and gcli built (a Mac); otherwise `-32005`. |
| `pick` | `{x, y}` in points | `{}` for nothing. For a part: `{document, node, name, path, part, partPath, face, point}`; `node` is the body, `part` its part, `face` its index in the body. For an annotation's mark, pin, label or mesh: `{layer, item}`. It answers from the view as left by everything asked before it: after `camera.set`, from the frame that draws the new camera. |
| `subscribe` | `{events}` | `{events}`. These events, in place of any asked for before. |
| `commands.set` | `{commands: [{id, title, key}]}` | `{shown, commands: [{id, key} or {id, refused}], problems}`. This session's commands, in place of any before. See "Commands and panels". |
| `panels.set` | `{id, title, rows}` | As `commands.set`'s. The panel `id`, added or in place of the one before. |
| `panels.clear` | `{id}`, or `{}` for all of this session's | `{}` |
| `commands.list` | `{}` | `{commands: [{client: {id, name, version}, id, title, key, starts?}]}`: every program's, as the person sees them. `key` is `null` for none. A package's command shown before its program runs has `starts: {id, state}`, its package and its program's state. |
| `commands.run` | `{client, command}` | `{}`. Uses another program's command as the person would: it hears `command`. One that `starts` a program is answered once the program has it, and only while it runs: `programs.propose` starts it, asking the person where it must ([catalogues.md](catalogues.md)); otherwise `-32005`. |

**A session changes only the layers it made:**
- **Layer ids are this session's own.** Two clients' `review` layers are two layers. The viewer
  knows each as `c<session>:<id>`, so a client's id may be up to 64 characters less that prefix.
- **Everything a session hears names its layers by its own ids:** reports, focus, picks and
  events.
- **Another session's layers** keep the viewer's ids, and can't be patched, cleared or focused.
- **When a session closes,** its layers stay until the person closes the file, or another layer
  replaces them.
- **Until the same program runs again:** a package's program, or an extension, is known by
  its id, and as its next session says hello, the layers its last runs left go from every viewer.
  So a program that crashed, was stopped and started, or is run again shows its layers once. A
  program with no id, the person's own, leaves them as above.
- **Or the launcher goes:** a viewer that joins another hub, a launcher started again or the Mac
  app's own, drops every session's layers the last one left, as nothing is left to clear them.

**With no viewer connected** (1.3), as before a page opens or after the last one closes:
- **Layers are kept,** set, patched and cleared in order, and shown when a viewer joins. A layer
  set or patched then is answered `{layer, title, shown: false}`; `layers.clear` answers `{}`;
  `layers.list` says `shown: false`. How a layer's targets resolve is said when it is shown, not
  then.
- **What needs the viewer's answer is `-32004`:** `describe`, `structure`, `focus`, `focus.step`,
  `focus.context`, the camera, `section`, `picture` and `pick`.

### Commands and panels

A program can give the person commands to use and panels to read, which GeometryView draws in its
own design on every surface: the browser, the iPhone and the Mac app. No code of the program's runs
in the viewer.

**Commands:** `{id, title, key}`. `key` is asked for, not given:
- **A key is a letter or a digit, or `shift+` and a letter** (`"n"`, `"shift+r"`). Shift with a
  digit types a sign, which keyboards differ on, so it is refused.
- **GeometryView's own keys win**, as the person has bound them; between programs, the first to
  declare commands wins.
- **The answer says which key each command was given,** or why it was refused (`"GeometryView uses
  this key"`, `"another command has this key"`).

**Panels:** `{id, title, rows}`; ids beginning `geometryview.` are the viewer's own (0.12). Each
row is one of:

| Row | Fields | Used |
|---|---|---|
| `heading` | `text` | |
| `text` | `text`, wrapped | |
| `value` | `key`, `value` (a string or number) | |
| `list` | `items`, strings | |
| `toggle` | `id`, `label`, `on` | `{command: id, panel, value: true or false}`. It flips at once. |
| `choice` | `id`, `label`, `options` (2 to 8 strings), `value` | `{command: id, panel, value: option}`. It is taken at once. |
| `button` | `id`, `label` | `{command: id, panel}` |

A row of a kind the viewer doesn't know, or one that can't be read, is left out, and listed among
`problems`. So is an id used twice in a panel: the first is kept. A program that changes a
toggle's or a choice's value itself sends its panel again.

**Where they show:**
- **In the Structure card, as its Programs view:** each program under its name, its commands as
  buttons with their keys, then its panels. The view shows when the first program declares
  anything, in place of the Library if that was showing, and with no file open too.
- **The shortcuts sheet** lists each program's keys under its name.
- **A program's commands and panels go with it** when its session closes, and when the viewer
  loses the launcher.
- **Nothing is drawn of the model for them.** A change to a panel changes the card alone.

**Limits:**
- A program's commands and panels: 32 KiB together (`-32002`, and none of the change is kept).
- 32 commands and 4 panels a program, and 64 rows a panel. Past one, the first are kept and the
  rest listed among `problems`.
- Titles, labels and values: 120 characters; a text row: 1,024 bytes; a list: 16 lines; ids: 64.
  A command, panel or row past one is left out, and listed among `problems`.
- The first 16 programs to declare are shown; another's answer has `shown: false`.

### Events

| Event | Params | When |
|---|---|---|
| `model` | `{files: [{document, name, kind?, path?}]}`; `[]` once everything closed | A file finished opening, or everything closed. `document` and `kind` as `describe` gives them. `path`, where the viewer has one: the Mac app's files, and those the launcher opened in a page; not one dropped on a page or read from a folder it connected. |
| `selection` | `{count, selected: [{document, node, name, path, face}]}`. The first 1,000 entries: each wholly selected body, and each face selected on its own (with `face`). In triangle mode, `{count, selected: [], triangles: [{document, node, name, path, triangle}]}`, the first 1,000 triangles in the order clicked. | The selection changed |
| `hover` | As `pick` for a part; `{layer, item}` for an annotation item (0.10), its pin, label, marks or meshes in the view, or its row in the Annotations list; or `{}`. In triangle mode, once the triangle under the pointer is known, `{document, node, name, path, triangle}` | It changed |
| `pick` | As `pick`'s result | The person clicked in the view, before the click selected anything |
| `camera` | As `camera.get`'s result | It moved; once a frame drawn at most |
| `style` | `{style, colour, dark}` | The look changed |
| `focus` | As `focus`'s result, or `{}` | The focus changed |
| `command` | `{command}`, or `{command, panel, value}` for a panel's control | The person used one of this client's commands or controls. Sent whether subscribed to or not. |

**A triangle,** in triangle mode, which picks single triangles of an STL file:
`{number, exact, corners: [[x, y, z] × 3], normal: [x, y, z], area}`.
- `number` is its facet's place in the file, from 0, or `null` when not known.
- `corners` are in the model's units, placed as shown, in the file's order. `exact` says they are
  the file's own numbers; otherwise they are as drawn, to the cache's precision.
- The number, and for the last triangle selected the file's own corners, are read from the
  cache file and the file as they are wanted. They can come in a later event than the triangle.
  Exact corners need a binary STL file that can still be read where it was opened from.
- `normal` is unit, from the corners' order: a file's own normals are not trusted.
- A `pick` answer does not name the triangle: it answers from the frame at once, and finding the
  triangle takes the GPU a frame. The `hover` and `selection` events that follow do.

**What events cost:**
- They are sent only to clients that subscribed to them.
- The page sends the launcher only those some client asked for. With none asked for, the engine
  makes none: the camera and pick reports run only while asked for.
- Nothing is sent while the view is still.

**A client that falls behind:**
- **Past 4 MB waiting to be sent:** events wait for the client to read. For `camera` and `hover`
  only the newest is kept, and the rest arrive in order.
- **Past 1,000 events waiting,** the connection closes: the client stopped reading.

### Limits

| What | Limit | Past it |
|---|---|---|
| A message | 16 MB | The connection closes (1009); its close frame says why, the person is told which program sent how much, and so is its log (0.17.2) |
| Requests | 1,000 a second | `-32002` |
| Requests waiting at once | 64 | `-32002` |
| A layer | annotations-1.md's limits | Refused in its report |
| Section planes | 6 | `-32602` |
| A program's commands and panels | 32 KiB, and "Commands and panels" | `-32002` |

### Errors

The JSON-RPC codes (`-32700`, `-32600`, `-32601`, `-32602`, `-32603`), plus GeometryView's own:

| Code | Meaning |
|---|---|
| `-32001` | Not authorised: no hello, or the wrong token |
| `-32002` | Over a limit; the message names it |
| `-32003` | Not this session's layer or panel |
| `-32004` | No model open; or no viewer connected, for a method that needs the viewer's answer ("With no viewer connected") |
| `-32005` | Not offered by this viewer (see the capability report); `data` lists what is |

## Versions

- **Additions raise the minor version,** which the capability report gives (`1.0`, `1.1`, …): a new
  method, event, shape kind or field.
- **1.1** (GeometryView 0.10 to 0.11.2) added to 1.0 (0.9): `focus.step` and `focus.context`; the
  report's `annotations.features`; files' `path` in `describe` and the `model` event; the `iphone`
  surface; and a report of this session's methods alone.
- **1.2** (GeometryView 0.12) added to 1.1: each file's `kind`, `step` or `stl`, in `describe` and
  the `model` event; and panel ids beginning `geometryview.`, which are the viewer's own and
  refused.
- **1.3** (GeometryView 0.15) added to 1.2: `style`, `projection` and `focus` in `describe`; and
  layers kept with no viewer connected, answered `shown: false`. A Mac app before 0.15 joined to a
  newer launcher speaks 1.2.
- **A breaking change needs `api/2` and an ADR.** A viewer may then speak both, and the handshake
  picks.
- **Version 2** ([protocol-2.md](protocol-2.md), ADR 0023) is version 1 and more: a client that
  offers `[2, 1]` gets it, and with it drawing on the model and the view.
