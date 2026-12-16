# Changelog

What each release changed, newest first. Releases before 0.11.2 are described in their notes on
[GitHub](https://github.com/atharvaaalok/geometryview/releases).

## 0.17.3 (unreleased)

### Fixed

- **A cut through parts that overlap is solid again.** Where two parts shared space at the cut and
  stood on a third, 0.17.2 drew no cut face: the cut looked hollow, and the third part showed
  through. Now every cut face is filled and hatched, to its own edges, with up to 24 parts at one
  point: copies or options drawn in place on a base, a revision laid over its part, an interference
  beside a third part, a result in the part it lies in. The part that comes first in the file shows
  where several overlap, as it does on their faces. A part that lies inside another shows in it,
  whichever comes first, and what an annotation layer draws shows before both. The same in the Mac
  app, the browser, the iPhone and pictures for AI apps.
- **No specks or lines of hidden parts in a cut face.** Where an edge or a wall of another part lay
  just behind the cut, dots of it could show through the hatching.
- **A result flush with a part's surface no longer tears** where that part itself reaches into
  another, as a result on top of a casting let into its base. And in a row of parts that each reach
  into the next, the earlier one shows over the later along the whole row, not at every other pair.

## 0.17.2 (2026-12-15)

### Added

- **An AI app can open the viewer empty:** `open_in_viewer` without a path opens the GeometryView
  app, the viewer in the browser, or a link for the chat app's own browser, with nothing in it, as
  starting it yourself does: you open a file or connect a folder there. A viewer already open keeps
  what it shows. Isolating parts, a style, a colour, triangles or an annotation layer still need a
  model, and asking for them without one says so.

### Fixed

- **Parts whose faces lie in one plane no longer show a jagged seam.** Where copies of a part, two
  revisions, or boards laid over each other share a face, the picture split the shared area along a
  triangle's diagonal and inked a line there. The part that comes first in the file, or in the first
  file opened, now shows over all of it, in every view and style, whole or cut, and it is the one
  you pick. A mesh that an annotation layer or an extension draws on a part's own surface shows over
  the part. The same in the Mac app, the browser, the iPhone and pictures for AI apps. Two cases
  remain: curved faces divided into different triangles, and a small part set flush into a much
  larger one when both are turned off the axes.
- **Lines along a part's back edges in a cut** are no longer drawn thicker than the rest, or as
  specks where a back face meets the cut.
- **A program that sends more than a message holds is no longer dropped in silence.** A message
  can be 16 MB at most; past that the viewer still disconnects the program, but now says so, for
  example "glint was disconnected: it sent 85 MB at once, and a message can be 16 MB at most", for
  30 seconds. The program's log and its line in the Programs view say the same. The close frame
  carries the reason, and the JavaScript and Python clients put it in the error a request
  rejects with (`closeCode` and `closeReason` in JavaScript). Before, a check that sent too much
  looked as if it never finished.

## 0.17.1 (2026-12-11)

### Fixed

- **The Mac app no longer quits on large models.** Metal lets a window keep 32 sets of memory
  resident on the GPU, and each piece of geometry took a set of its own as it arrived. A large file
  looked at for a while, as its parts were drawn finer, or twenty files opened together, ran out,
  and the app quit. Geometry now joins one shared set once it is resident. Pictures that AI apps
  draw with the Mac's engine had the same limit. The viewer in a browser and on iPhone was never
  affected.
- **Many files opened together no longer widen the Mac window** past the screen: their names,
  under the title, are cut short instead.

## 0.17.0 (2026-12-09)

### Added

- **The detail card folds to its head:** its tone, layer and place, and its title. The round button
  at the right of its first line folds it and opens it again, and so does a click or tap on its
  head. It stays folded or open as the focus moves from item to item. On a phone, the folded card
  leaves the view below it to the model; in a window it keeps to the right, and opening it never
  covers the focused item. A program's card folds the same way, to its name and title.
- **A link asks for the card folded,** with `card=folded`: for a page that embeds the viewer in a
  small frame, or a link meant for a phone. [Docs/api/links.md](Docs/api/links.md) says more.

## 0.16.0 (2026-12-09)

### Added

- **A link opens annotation layers over its model, and an item in focus:**
  `?import=/examples/mount.step&layer=/examples/mount.annotations.json&focus=n1`. `layer=` repeats
  for more, each a layer of its own; the focus is made as choosing the item in the list makes it.
  Sample entries in `samples/index.json` take a `layers` list. Like a link's models, layers come
  from the viewer's own site alone, and what a link can't show is said in the status card.
- **A page of the viewer's own site can show it embedded,** with `embed=1`: the model, its layers
  and the focus list, the item's card, and the style, section and other ways of looking, with no
  Library, no files to open and nothing added to the page's history, and a button that opens the
  same view on a page of its own. Only pages of the viewer's own origin may frame it, by its
  headers where it is served with them and by its own check everywhere; without `embed=1`, none
  may, as before.
- **The npm package's `web/` folder serves from any static host** as it is, in a folder of its own,
  for a site's pages to link to and embed. [Docs/api/links.md](Docs/api/links.md) says how.

### Changed

- **A link's paths are read as links from the fixtures folder,** so a path from the site's root,
  `/examples/mount.step`, names that file; before, it was joined to the folder's name.
- **A model a link opens is kept by its address and contents,** so one changed on the site under the
  same name and size is imported again, rather than shown as it was.

## 0.15.0 (2026-12-08)

### Added

- **`describe`** (protocol 2.4 and 1.3) says the state a program starts in: the look, the
  projection and the focus, as the `style` and `focus` events and `camera.get` give them; so does
  `open`'s answer. A viewer before 0.15 says none of them.
- **The `model` event** comes as the viewer changes too: what a viewer that joins has open, and
  nothing as the last one leaves.

### Changed

- **The `host` event** comes each time the viewer a program reaches changes: a viewer joining,
  another becoming the newest, the last one leaving. Its report says whether one is connected.
- **A count of crowded pins says `×3`,** not `3`, which read as an item's label. With the pointer
  on it, it lists its items beside it, each with its tone's shape and its label, strongest first;
  the pointer on a line lights that item, and choosing the line focuses it.
- **Parts made quiet keep a trace of their own colour,** around a focus and while a layer tones
  anything: the quiet look a quarter of the way to each part's colour, so the parts still tell
  apart and the tones still stand out. So does an extension's `quiet` appearance.

### Fixed

- **A second GeometryView** that finds the port taken, such as a second AI app's, says its viewer
  runs no extensions, and why: another GeometryView, with its process and address, or another
  program. The Extensions page shows it in place of its list, a page says it as it connects, and
  the AI app's tools for extensions and programs answer with it, rather than finding nothing. To
  use extensions there, quit the other and start this one again, or open the other's address.
- **`describe` in the browser** gives every file's size, and its hash after a first import too,
  as the Mac app does; before, it gave no size, and no hash until the file was opened again.
- **With no viewer connected,** what a program shows is kept, in order, and shown when one joins:
  layers, drawings, appearances, views, its section, focus and hover. Before, setting one was
  refused and dropped, and clearing a layer was refused. The answer says it isn't shown yet; what
  needs the viewer's own answer, such as `describe`, still says no viewer is connected.

## 0.14.0 (2026-12-08)

What the geometry linter's readiness review found, checked one by one and fixed where it held:
dimensions that read well at any span and from any side, programs that run again cleanly, viewers
offered what they do, hooks asked together, and tighter checks around extensions.

### Added

- **Dimensions** (protocol 2.3) take `side`, the direction in the model they stand off to, so one
  no longer flips as the view turns. A short one draws its arrows outside, pointing in, and its
  value beside; with a negative offset, the value goes on the line's far side from the part.
- **Lines** take `arrows`: at their `start`, `end` or `both`.
- **Appearances** take `quiet`: the style's own quiet look, the one layer focus gives the rest of
  the model, in every style.
- **A hover answer** of `{"show", "default": true}` keeps the viewer's own hover and shows more.
- **The `host` event** tells a program when the viewer it reaches changes, with the new
  capability report.
- **`gcli annotate-check --drawings`** finds dimension arrows that cross, values over the part or
  between the line and the part, and text over lines.

### Changed

- **A program that runs again** replaces what its last run showed, rather than showing both: its
  layers are tied to its package, or its extension's id. A viewer that joins another hub drops
  what the last hub's programs showed.
- **A program's section** shows while it runs; the person's own comes back when it stops, or as
  soon as they change the section themselves.
- **The capability report describes the viewer,** not the launcher: a Mac app older than the
  launcher is offered only what it does, and is answered `-32005` for the rest.
- **A newer viewer** is shown what programs show in the order they set it, sets still on their way
  included.
- **Hooks:** every program at a hook point is asked at once, within the viewer's time, rather than
  one after another; a card asks a program that hooks only its own items about those alone.
- **A package's command keys** are taken only once its program runs; its Run button and menu
  entries show as before.
- **AI apps** see a package's commands before its program runs: running one asks the person to
  start it. `start_program` asks too for a program the person stopped, or that stopped itself.
- **The install sheet** says what code inside the viewer sees: the models you open, their shapes,
  names and pictures, and none of your other files; and, if it may reach the network, that it can
  send what it sees there and load more code from there.
- **Another publisher's extension** in GeometryView's catalogue is marked "Listed by
  GeometryView, code not reviewed", wherever it shows: its files are checked, its code isn't
  reviewed. Its manifest's publisher must be its entry's. A listing's packages are signed, by one
  key its later versions keep.
- **The Mac app without a launcher** says "here", not "in a browser", and how to run programs.
- **Links** open models and fixtures from the site's own files only, and the scripted checks keep
  to the data they make themselves.
- **The page packs drawn meshes** in a worker it keeps for them, and keeps the last few packs, so a
  focus stepped back to, or a drawing set again, shows without packing.
- **The focus steps** by the same rules in the engine, the page and the Mac app.
- **Tighter checks** around extensions: a program's file must be in its package and executable at
  install; local network names are refused at install and at each fetch; the viewer runs only on
  a page of its own; the Mac app and the launcher each prove they hold run.json's token before
  joining, and the app reads nothing of `~/.geometryview` but run.json; extensions' web views in
  the Mac app have no peer connections; a program's name is looked up on the `PATH` once, in
  absolute folders alone; the Mac app's scripted checks press Install only in a test's copy.

### Fixed

- **Every frame costs what 0.12's did again.** Since 0.13, drawn meshes with no outline and parts
  lit in an extension's colour made every frame dearer, used or not: by 0.24–0.28 ms on WebGPU, and
  0.17 ms on Metal for a 10M-triangle model. Neither costs anything now until it shows
  (`Docs/measurements/extensions/release-0.14.0.md`).
- **A long homepage** wraps inside an extension's page, rather than running past its edge.
- **A layer file** whose id is in a program's form (`c1:…`) shows as the file's own.
- **The TypeScript types** give protocol 2.2's and 2.3's fields and the package and launcher
  methods, and a test keeps them in step with protocol-2.md.
- **`EXTENDING.md`** said a package added from a folder could read files without
  `permissions.files`; every package's program needs it.
- **The WebAssembly tests** run the mesh edges' tests too.

## 0.13.1 (2026-12-07)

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
