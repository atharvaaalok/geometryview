# Packages

How an extension is added to GeometryView, kept, and run: ADR 0023, decision 7. A package holds
what an extension needs: code that runs inside the viewer, a program that runs beside it, styles,
panels, or any of them.

**Status: preview,** as [protocol-2.md](protocol-2.md) is. Packages are found and installed from
catalogues, on the Extensions page ([catalogues.md](catalogues.md)); a folder of the person's own is
added with the CLI.

## A package

A folder with a manifest at its root, `geometryview-extension.json`
([manifest-1.schema.json](manifest-1.schema.json)):

```json
{
  "schema": "geometryview.extension/1",
  "id": "com.example.heat",
  "name": "Heat viewer",
  "publisher": "Example",
  "version": "1.2.0",
  "description": "Heat over the model, played from its own panel.",
  "engines": { "geometryview": ">=0.11.0", "api": [2] },
  "inside": { "module": "heat.mjs" },
  "outside": {
    "darwin-arm64": { "command": "bin/solver", "args": ["--serve"], "start": "model" },
    "linux-x64": { "command": "node", "args": ["solver.mjs"] }
  },
  "permissions": { "network": ["https://data.example.com"] },
  "contributes": {
    "commands": [{ "id": "panel", "title": "Show the controls", "toolbar": "palette" }],
    "hooks": ["hover"],
    "panels": [{ "id": "controls", "title": "Heat", "page": "panel.html" }],
    "styles": ["styles/heat.json"]
  }
}
```

- **`id`** is reverse-DNS, and the package's name everywhere: its folder, its storage, the
  person's order of hooks.
- **`version`** is semver. **`engines.geometryview`** is a range, as npm reads one (`>=0.11.0`,
  `^0.11`, `0.11.x`, `>=0.11 <0.13`): a package for other versions isn't run, and says why.
- **`inside.module`:** one ES module the viewer runs in its sandbox, on every surface
  ([protocol-2.md](protocol-2.md), "Extensions inside the viewer").
- **`outside`:** a program per platform (`darwin-arm64`, `darwin-x64`, `linux-x64`,
  `linux-arm64`, `win32-x64`, or `any`), which the launcher starts (below). `command` is `node`,
  the launcher's own Node; a path with a `/`, a file in the package; or, in a package the person
  adds from a folder of their own, a name, looked for on their `PATH` as they add it (0.12): where
  it is found is kept, and run whatever `PATH` the launcher has, as a login item's is short. A name
  not found is refused then, saying so; one gone since fails, saying to add it again. One added
  before 0.12 is looked for once, as it first starts, and kept the same way. A folder on the `PATH`
  that isn't absolute, such as `.`, is never looked in. A package from a catalogue may not name a
  command on the `PATH`. `start` is `enabled` (the default: while the package is enabled), `model`
  (once a model is open) or `asked` (when the person starts it).
- **`permissions.network`:** the origins the extension may reach, https, or http on this
  computer. One on this computer or its network is reached only by a package the person adds from
  a folder of their own ([catalogues.md](catalogues.md), Installing). Nothing else is asked for: a
  program outside runs as the person's programs do.
- **`permissions.files`:** `["open"]`, the files the person opens in the viewer, which
  `files.read` gives its code (below; 0.12, so with `engines.geometryview` `>=0.12.0`).
- **`contributes`:** what it adds.
  - `commands`, as `commands.set` gives them (protocol 2), each with `when: {files: ["step",
    "stl"]}` if it is only for files of those kinds (0.12, so with `engines.geometryview`
    `>=0.12.0`): shown in the viewer before the program runs (below);
  - `hooks`, the points it may answer (`hover`, `click`, `card`): `hooks.set` asks for no others;
  - `panels`, its HTML pages, each shown by `html.show {id}` with no `html`;
  - `styles`, files of [style-1.schema.json](style-1.schema.json) (below).

A manifest needs `inside`, `outside` or a style: one that adds nothing is refused. **A manifest with
any problem is refused whole,** saying each: the viewer runs nothing of a package it can't read
all of. The launcher and the page check it with the same code (`Web/viewer/api/manifest.js`).

Two examples, each a package:
- [a simulation viewer](examples/extensions/simulation/), inside the viewer, its controls a panel;
- [two styles](examples/extensions/styles/), a package of styles alone, which runs nothing.

## Adding one

```sh
geometryview extensions add ./heat            # a copy, kept by GeometryView
geometryview extensions add ./heat --link     # the folder where it is, for developing one
geometryview extensions list
geometryview extensions disable com.example.heat
geometryview extensions enable com.example.heat
geometryview extensions remove com.example.heat
```

- **A copy** goes to `~/.geometryview/extensions/<id>/<version>/`. One with the same id is
  replaced. Links in it are refused; so are more than 20,000 files, 512 MB, and a manifest naming a
  file the package doesn't hold. `.git` and `.DS_Store` are left out.
- **A link** is for developing one: the package is read where it is, each time it starts. A change
  shows when it starts again: reload the viewer for its module, panels and styles, and
  `geometryview programs stop` then `start` for its program. A change to its manifest is read when
  `extensions.json` next changes (`disable` then `enable` does it), or the launcher starts.
- **`~/.geometryview/extensions.json`** records what is added: each package's version, whether it
  is enabled, where a linked one is, and the catalogue one came from, with its publisher's key. A running launcher sees it change, and starts and stops
  what it runs to match: nothing needs restarting.
- **Removing one leaves what it kept** in `~/.geometryview/storage/<id>.json`, and says so.

## Programs

A program the person runs anyway, written in any language, is added from a description: a
manifest with `outside` alone, kept where it is.

```sh
geometryview programs add ./linter.json
geometryview programs list           # each with its state, as the running launcher has it
geometryview programs start com.example.linter
geometryview programs stop com.example.linter
geometryview programs remove com.example.linter
```

**The launcher starts them:** each enabled package's program for this computer, as its `start`
says.
- **In its environment:** `GEOMETRYVIEW_PROGRAM` (its id), `GEOMETRYVIEW_TOKEN` (a token of its
  own), `GEOMETRYVIEW_PORT` and `GEOMETRYVIEW_HOME`. The JavaScript and Python libraries' `connect`
  read them first, so a program started this way needn't read `run.json`. A program from a
  catalogue is given what programs need of the launcher's environment besides (`PATH`, `HOME`,
  `USER`, `SHELL`, `LANG` and `LC_*`, `TZ`, `TMPDIR`, `TERM`, and Windows' own), and none of the
  person's other variables, their tokens and keys; one linked from the person's folder, all.
- **Its command** is `node` (the launcher's own), a file in the package, which must be runnable,
  or a name found on the person's `PATH` as it was added (above). A file the package doesn't hold,
  or doesn't mark runnable, is refused as the package is added or installed. One that can't be run
  or can't start is `failed` at once, saying why, and isn't started again.
- **The hub knows it by its token,** whatever name it says: its hooks, panels, storage and files
  are its package's. `welcome.package` says `{id, version}`.
- **Its output** goes to `~/.geometryview/logs/<id>.log`, 4 MB at most a run.
- **It stays running:** one that crashes is started again after 2 seconds; after 3 crashes in 5
  minutes it is left stopped, as `failed`, and the list says why. One that ends well is left
  `exited`.
- **It stops** when the launcher does, or the package is disabled or removed: asked to end
  (SIGTERM), then made to after 3 seconds.
- **States:** `running`, `restarting`, `stopped`, `exited`, `failed`, `waiting` (for a model to
  open) and `disabled`.

**Its commands show before it runs** (0.12): each enabled package's manifest commands are in the
viewer (its toolbar and Programs view) from the start, as its program's would be, those with a
`when` only while a file of its kinds is open. Their keys are taken only once the program runs, so
a key pressed by chance, or meant for another program, starts nothing. Pressing one starts the
program, whatever its `start`, as the person's own asking; the command reaches it once it has
declared that command with `commands.set`, right after its answer: so a program listens for
`command` before it declares them. If it hasn't in 15 seconds, the viewer says why: the program's
state, why it stopped, and its log. Once it has declared its commands, they are its own, and go
with it; a manifest command's `when` holds for them too. So a program a person runs on a file now
and then is best `start: "asked"`: nothing runs until they press it.

**Its state shows beside them:** each enabled package's program has a Program panel in the
Programs view, with its state, why it stopped, and Start or Stop; so does its page among the
Extensions page's installed (0.12). The panel is the viewer's: it isn't in the program's own
report, and isn't added to one that shows four panels of its own. Panel ids beginning
`geometryview.` are the viewer's, and `panels.set` refuses them.

**From a program:** `programs.list`, `programs.start {id}` and `programs.stop {id}` are the
launcher's, for clients holding its own token (the CLI's); each answers with the list.

## Inside the viewer

**A package's module runs in one viewer, the newest:** the page or the Mac app a person opened last
is told by the launcher which packages to run (`extensions.run`), and the viewer before it to run
none. Every viewer is told the packages' styles: they are data, and run nothing. A package added,
enabled or removed changes what each runs and lists at once. Its sandbox and limits are
[protocol-2.md](protocol-2.md)'s.

**Without a launcher**, as on the hosted site and the iPhone, packages come with X8's Extensions
page, kept in the browser's own storage: those that run inside alone, and styles. The Mac app does
the same while no launcher runs (0.12), in its extensions' web store, and joins one by itself once
one does: the launcher's packages then run, and the app's own wait until it goes.

## What a package's code may reach

- **`package.read {path}`:** a file of its own package, `{bytes, size}`, `bytes` base64; 12 MB at
  most. Paths outside it are refused.
- **`storage.get {keys?}` and `storage.set {values}`:** JSON values by key, kept from one run to
  the next, its own: `~/.geometryview/storage/<id>.json`. `null` takes a key away. 1 MB, 1000
  keys and keys of 128 characters at most; writes land in order. For a package's program and an
  extension inside, through the launcher.
- **`html.show {id}`** with no `html`: the panel the manifest names, its page read from the package.
- **`files.read {document, offset, length}`** (0.12), with `permissions.files: ["open"]` in its
  manifest, which the install sheet shows: the bytes of a file the person opened in the viewer,
  wherever it came from (dropped on the page, from a folder they connected, the iPhone's files, or
  one the launcher opened), as `{document, offset, size, bytes}`, `bytes` base64. `document` as
  `describe` numbers files, 0 unless given; `offset` 0 unless given; `length` 1 to 4 MiB, 4 MiB
  unless given; past the file's end, fewer bytes or none. So a parser, in a program or in
  WebAssembly inside the viewer, reads the exact file the person sees. The person's own programs
  (the launcher's token) are offered it too; a package's code without the permission isn't.

## Styles

A style is data over a built-in style ([style-1.schema.json](style-1.schema.json)): it names one as
its base and changes its settings. No shader code: it draws as the built-in styles do, on every
surface.

```json
{
  "schema": "geometryview.style/1",
  "name": "Sepia print",
  "base": "illustration",
  "sheet": { "colour": "#EFE5CF" },
  "ink": { "colour": "#3B2A1A" },
  "parts": ["#D9A866", "#B9C9A4", "#E3B9A0", "#C7B08A"]
}
```

- **What it may change:** the sheet behind the model (colours, vignette, grain, the drafting grid),
  the ink (colour and widths), the shadow, the colours parts take in turn, hover, selection,
  ambient occlusion, ghosts, and a physical style's studio lights. What it doesn't say is its
  base's. A sheet's colour says whether it is dark, so the chrome over it turns light.
- **Read strictly** by the engine (`Engine/render/style_data.cpp`): an unknown key, a colour not
  `#rrggbb` or a number out of range is refused, saying where. A style that can't be read isn't
  listed.
- **The person chooses it** in the look card, where the package's styles show in a row of their
  own after the built-in ones. The look remembers it by `<id>/<file>`; while its package is gone,
  the view is drawn in its base, and the style comes back with it.
- **Programs hear it** as the `style` event: `{style, colour, dark, extension}`, `style` its name
  in lower case and `extension` its key.
- **Pictures** of what the person sees are in it. Pictures of other views the launcher draws with
  gcli are in its base for now.

## The login item

```sh
geometryview service on       # keeps a launcher running from when the person logs in
geometryview service status
geometryview service off
```

So programs and the Mac app find a launcher without the person starting one:
- **on the Mac,** a LaunchAgent, `~/Library/LaunchAgents/com.aalok.geometryview.launcher.plist`,
  started again if it ends badly, its output in `~/.geometryview/logs/launcher.log`;
- **on Linux,** a systemd user unit, `geometryview.service`.

It runs `geometryview --service`, which waits while another launcher holds the port, then serves.
It is off until the person turns it on, and is refused from npx's cache, which npm may clear: it
needs GeometryView installed (`npm install -g geometryview`).
