# Changelog

What each release changed, newest first. Releases before 0.11.2 are described in their notes on
[GitHub](https://github.com/atharvaaalok/geometryview/releases).

## 0.13.1 (unreleased)

A home for extensions: GeometryView's catalogue in a repository of its own, and a gallery of it.

### Added

- **A gallery of extensions** at [geometryview.github.io/extensions](https://geometryview.github.io/extensions/):
  everything GeometryView's catalogue lists, searchable, each with what it works with, what it
  reaches and its signature, a link that opens it in the viewer, and the command that installs it.
- **A link to an extension,** `?extension=<id>`, opens the Extensions page on its entry, where the
  person installs it or doesn't. No sheet opens by itself.

### Changed

- **GeometryView's catalogue has a repository of its own,**
  [geometryview/catalogue](https://github.com/geometryview/catalogue), and viewers read it there.
  A publisher lists an extension with a pull request adding one file; it is read as viewers read
  it, and its package checked as an install would, before anyone looks at it. What was installed
  from the old address is updated from the new one, and keeps what it kept; viewers before 0.13.1
  read a copy of it kept in step at the old address.
- **`Tools/catalogue.mjs`** packs GeometryView's examples and writes their entries into the
  catalogue's repository (`--into`); `catalogue/listed.json` is gone.

## 0.13.0 (2026-12-07)

What extensions still couldn't build: the geometry linter's four asks (phantoms, dimensions that
stand off, a hover of its own, shapes for each place), a program's own close views, focus and
hover, and the pointer and keys.

### Added

- **Phantoms** (protocol 2.2): a drawing's mesh may be drawn with `cap: false`, open where a
  section cuts it; `outline: false`, with no outline round it; and `edges` with a look of their
  own (colour or tone, width, pattern, how they show where hidden), its creases, border and
  outline drawn as its own lines, the outline found again as the view turns. Or `edges: false`, none.
- **Dimensions** (protocol 2.2): a drawing's `dimension` item measures from `from` to `to`, its line
  standing off by `offset` points with extension lines and arrows, its value its `text` or its
  length, set beside it by the label service without a pin. A line takes an `offset` too.
- **Hooks of one's own** (protocol 2.2): `hooks.set` takes `scope: "own"`, with `targets`, so a
  session is asked of hover and clicks only over its own drawings' and layers' items and the parts
  it names, as the pointer moves between bodies (`faces: true` for faces); elsewhere the viewer
  hovers and clicks at once. The Annotations list's hover is asked as hover. An appearance's `lit`
  takes a colour.
- **Views, focus and hover for extensions** (protocol 2.2): `views.set` shows a close view beside
  the main one, as an annotation's detail view; `draw.focus` makes one drawn item stand out while
  every other steps back, the others' meshes quiet, in glass or hidden; `draw.hover` shows an
  item's label as hovered; `camera.frame` takes `turn`, and `camera.back` goes back to the view
  the first such framing left. The built-in annotations use these and nothing else an extension
  can't: the layer check holds them to it.
- **`annotate-check --drawings`:** a program's drawings, alone or over a layer, held in every view,
  style and size to the label layout's checks: fixed text over another, over the cube or off the
  view, service text and values as a layer's. A drawing's report now lists text with characters
  drawn as `?` (`missingGlyphs`).
- **Pictures in an extension's style:** the engine's pictures (`GeoRenderOptions.style_data`) take
  a style given as data, as the live view does.
- **Pointer and key events** (protocol 2.2): a session subscribed to `pointer` hears each press,
  release and move (a move at most once a frame) in the view, with the buttons, modifiers and what
  is under it; one subscribed to `key` hears the letters and digits nothing else takes.

### Fixed

- **Hover no longer blinks** at a face's edge while a program answers it: the answer shown stays
  until the next.
- **Pins keep clear of a drawing's fixed text,** as the protocol said: a pin, or a count, under it
  is left out, as under the view cube. A legend's title no longer touches its top value.
- **protocol-2.md's examples** now run against the viewer as written; two that didn't match what
  it answers were corrected (`hooks.set`'s answer, `scene.faces`'s `kind`).

### Changed

- **Outlines between parts:** neighbouring bodies' tags now run to 126, not 127, so two parts
  whose places in the file differ by a multiple of 126 share one and have no line between them,
  where before it was 127.

## 0.12.0 (2026-12-07)

Programs from the viewer: a package's Run button, and the Mac app with or without a launcher.

### Added

- **The Run button:** a package's commands show in the viewer (its toolbar, keys and Programs
  view) before its program runs, and pressing one starts the program and hands it the command.
  A command with `when: {"files": ["step"]}` shows only while such a file is open. If the program
  doesn't take the command within 15 seconds, the viewer says why, from its state and log. With
  `start: "asked"`, nothing runs until the person presses it.
- **Start and Stop** for each package's program, with its state and why it stopped: in the
  Programs view, and on its page on the Extensions page.
- **`files.read`** (protocol 2.1): an open file's bytes, wherever the person opened it from, for
  their own programs and for packages that ask for `permissions.files: ["open"]`, which the install
  sheet shows.
- **Each file's `kind`,** `step` or `stl`, in `describe` and the `model` event (protocol 1.2).
- **The Mac app joins a launcher by itself:** as a file opens, as its Extensions page opens, and
  when one starts later. Without one, it keeps extensions that run inside it, and styles, itself,
  as the browser and the iPhone do.
- **A program named alone,** such as `python3`, is found on the person's `PATH` as they add a
  package from a folder of their own, and where it was found is kept and shown. A package from a
  catalogue may not run one.
- **GeometryView's catalogue lists others' packages** from `catalogue/listed.json`, each package
  downloaded and checked as an install would by `node Tools/catalogue.mjs --check`.
- **EXTENDING.md's "A checker with a Run button"** walks through such a package.

### Changed

- **The hosted viewer is at https://geometryview.github.io/,** an origin of its own, from
  2026-12-07: what it keeps in the browser is no longer shared with other sites on
  atharvaaalok.github.io. The old address sends every page to the same page there. Models and
  extensions kept in the browser at the old address stay there: open or install them again.
- **The protocol is 1.2 and 2.1;** panel ids beginning `geometryview.` are the viewer's own.
- **The extensions' hook order** is kept in one place for each store: the launcher's, or the
  browser's or Mac app's own. The page keeps no copy beside the launcher's, and the Mac app's
  earlier one starts its own store's order, and is no longer written.
- **`programs.start` and `programs.stop`** answer once the program has started or stopped.

## 0.11.2 (2026-12-07)

Fixes to 0.11, found by reviewing it as an extension's author would, and hardening of where
extensions run.

### Fixed

- **Section hatching** is whole again, and the same picture every time: since 0.11.0 the lines on a
  cut broke into dashes that changed from run to run on Metal. Cut pictures are again those of
  0.10.1.
- **A part an extension fades** with an opacity of its own stays under the pointer, so a hover
  answer that fades the part it is over no longer flickers; on a part the person ghosts, the
  opacity multiplies the ghost's. A drawing's see-through mesh is still clicked through.
- **Programs in packages run:** a program keeps the permissions its zip records; one that can't be
  run says why, once, and isn't restarted.
- **Updates** are only to newer versions; an older one installs only when asked for by version.
- **An extension's settings** that can't be read are an error, never replaced with empty ones.
- **`measure_model`** finds repeated and unnamed parts by the names `get_structure` shows, with
  `[n]` for the nth of a name.
- **A layer beside a model with a dotted name** (`part.v2.step`) is found as that model's.
- **When the viewer a program drives changes** (a newer page, or the Mac app), what the program
  showed moves to the new one, and nothing is left on the old.
- **`picture` with a view** is drawn apart from the person's view, never in it.
- **The Mac app** stops a packaged extension when it leaves the launcher, saying why, instead of
  running it without its package.
- **The CLI** refuses an argument it doesn't take, starting nothing; `--version` says its version,
  and `--help` after a command exits 0.
- **Drawings:** `offset` is refused on anything but text, and a dash list's message says which
  lengths it takes.

### Hardening

- Extensions inside the viewer run in a tighter sandbox: no `eval`, no Worker of their own, no
  WebRTC, and the network only through a checked `fetch` (methods, headers, sizes, never the
  viewer's own origin). They see the open files' names, not their paths.
- Packages are checked once, by one module, for every store: size, SHA-256, signature and key; a
  package from a catalogue may not reach this computer or its network; downloads' redirects are
  checked; nothing is unpacked before Install. Where a package came from is remembered after it is
  uninstalled, and one that comes back from elsewhere starts with its settings cleared.
- The install sheet names the command a program runs and what it can do; Cancel has the focus. An
  AI app starting a program the person starts themselves asks the person first.
- Programs from a catalogue get the environment programs need, not the person's other variables.
- The Mac app and the iPhone shell answer only their own page; Shift at launch is safe mode on the
  Mac.
- The launcher answers a malformed path with 400.

### Changed

- **The capability report** is the session's own: it lists only the methods the session is
  offered, `storage` among the groups where it has it, and `iphone` as the iPhone's surface.
- **Protocol version 1 is 1.1**, which it had become with 0.10's and 0.11's additions.
- What the hub can't deliver and nothing waits on is said on the page's console, or by the
  launcher with `GEOMETRYVIEW_DEBUG` set.

### Docs

- `EXTENDING.md` walks through a first extension, from manifest to catalogue; its code is run by
  the tests as printed.
- ADR 0023 says what each milestone built and what isn't built yet; ADR 0020 says which of its
  decisions 0023 replaced.
- The npm README covers `extensions`, `programs` and `service`; `packages.md` says how a program's
  command is found, and when a linked package's change shows.
- `Docs/measurements/extensions/release-0.11.2.md` times what 0.11's extensions cost with none
  enabled: frames as 0.10.1's (but 0.1 ms on Dawn at 10M triangles), a page engine 16% larger.
