# ADR 0016: The launcher: the viewer on any computer, and AI apps through it

Status: accepted (2026-11-07). P5 of ADR 0013.

## Context

S1's launcher gave AI apps four tools: `open_model`, `get_structure`, `render_view` and
`open_in_viewer`. They were backed by `gcli` and the GeometryView app, so they worked only on a Mac.

P4 made a viewer that runs in any browser. P5 had three aims:
- serve that viewer from the same launcher;
- bridge it to the AI app;
- package it so Claude, Codex and ChatGPT install it on Windows and Linux as well as the Mac.

## Decisions

**1. One Node launcher, no dependencies, two modes.**
- `geometryview` serves the viewer on 127.0.0.1 and opens it in the default browser.
- `geometryview --mcp` is the tool server an AI app starts. It starts the viewer's server the
  first time a tool needs it.
- Node is all it needs: Claude ships it, and `npx` brings it to Codex and ChatGPT.

**2. The server trusts only this machine, this run and the page it served.**
- It listens on 127.0.0.1 and answers only requests that name it by its loopback address. That
  shuts out DNS rebinding.
- A random token is passed to the page in its URL. Since 2026-12-05 (ADR 0020, E5) it is kept in
  `~/.geometryview/page-token` (0600, in a 0700 folder) from one run to the next, so the page can
  join a restarted launcher. It still opens nothing on its own: the bridge also takes only the
  page's origin, and each file needs a grant made this run.
- A model file is served only when the AI app asked to show it, under a random path, with the
  token. Static files cannot leave the viewer's folders.
- The bridge is a WebSocket. It takes only the page's own origin with the token, so another site
  in the same browser can neither read a file nor drive the viewer.
- Every response carries the cross-origin isolation headers, which the importer's threads need.

**3. The bridge is plain JSON over a small WebSocket written here.**
- Requests carry `{ id, method, params }`; answers carry `{ id, result }` or `{ id, error }`.
- `Launcher/src/websocket.mjs` implements just what the bridge needs: the handshake, masked text
  frames from the page, ping and close.
- The page reconnects if the launcher restarts. Until 2026-12-05 it couldn't, because each run made
  a new token and refused the page's old one.
- A peer that goes without a close frame, as a stopped program or a closed browser does, ends the
  connection on its side, and the launcher ends it too (fixed 2026-12-05: the HTTP server keeps
  sockets half open, so such a page or client had lingered).

**4. Without a native engine, the tools work through the page, which the person sees.**
- On a Mac with `gcli` built or bundled, the tools keep S1's native path. Pictures need no browser
  there, and `open_in_viewer` opens the GeometryView app.
- Anywhere else, or with `GEOMETRYVIEW_ENGINE=page`, the launcher opens the viewer in the browser and
  asks it to:
  - import or open the file, and describe it;
  - list its tree;
  - draw the picture asked for: the direction, the style and colours, parts shown alone, the cuts
    and the size.
- The viewer keeps showing what was asked for, so the person sees what the AI looked at.
- A picture is the view as drawn:
  - cropped to the part the cards leave clear;
  - letterboxed with its own background;
  - drawn through a snapshot that does not wait for the frame loop, which browsers pause for
    hidden pages.

**5. Packaging carries the viewer everywhere, and the native engine where it exists.**
- `scripts/web.mjs` gathers the page, its engine, its importers and fonts into `Launcher/web`.
- That folder goes into:
  - the npm package: 4.5 MB, run with `npx` from a packed tarball;
  - the `.mcpb` bundle, which now declares macOS, Windows and Linux.
- The bundle adds the native engine where it was built.
- In the repository, the launcher serves the sources and builds directly, so an edit shows at once.

## Consequences

- **Claude, Codex and ChatGPT can open, outline and picture models on any computer with a
  browser that has WebGPU.**
  - On this Mac, through the browser: `open_model` took 1.1 s on PLE120, opening the browser and
    importing; `render_view` 48–270 ms.
  - The 10M STL took 3.2 s in headless Chrome.
- **A Windows or Linux run** is still to be done (P7).
- **The AI's pictures change what the person sees** (look, cuts, parts shown alone). That is
  intended, but a person in the middle of their own work may not want it. A separate,
  invisible view for the AI would need a second set of render targets; it waits for a need.
- **The end-to-end test** (`GEOMETRYVIEW_E2E=1`) needs Chrome and a GPU, so it is not part of the
  default suite.
- **Found along the way:** Metal allows only a few timing counter buffers across the whole system.
  With dozens of viewer tabs open, the renderer's query set could not be made, and every frame
  failed with it. The renderer now adopts the query set only once the GPU confirms it, and goes
  untimed otherwise.

## Addendum: GeometryView, and launching it (2026-11-08)

The product was called just "Geometry", after the folder it was built in, which is meant to hold
other geometry projects too. It is now **GeometryView**: plain about what it does, and not tied to
CAD or to one format, since IGES, OBJ, PLY, 3MF and glTF are planned. The repository moves into
a `geometryview` folder of its own.
- **Renamed:** the app (`GeometryView.app`, bundle ID `com.aalok.geometryview` on the Mac and the
  iPhone), its helpers and build outputs (`geometryview-*`), the Swift module, the `geometryview`
  command, npm package, MCP server and `.mcpb`, the `GEOMETRYVIEW_*` switches, the page's title,
  and the `GeometryView-Size` header.
- **Kept:** the `geo`, `Geo`, `geo_` and `GEO_` code prefixes, the `.geoblob` format and its magic,
  and the iPhone shell's `geo://` scheme, so no saved model or library is lost.
- **What a new bundle ID costs:** the Mac app starts with a new sandbox container. Its settings can
  be carried over with `defaults`; its library's folders must be connected again, since their
  bookmarks belong to the old ID. The iPhone app installs beside the old shell.

**Launching:**
- `cmake --build --preset release --target install-app` mirrors the app into `/Applications` and
  registers it. STEP and STL files name their system types (`org.iso.step`,
  `public.standard-tesselated-geometry-format`) at rank Default, so a double-click opens them in
  GeometryView unless another app was chosen.
- The app has an icon: a part drawn in Studio by our own renderer.
- `npm link` in `Launcher/` puts `geometryview` on the PATH; `geometryview [file]` opens the viewer.
- **The viewer is at 127.0.0.1:47700 each run.** On a new random port each run, the browser had
  kept the library and look for a new origin every time, so both were lost. A second launcher finds
  the first by its identity route (`/geometryview.json`) and opens the browser there; one that finds
  the port held by something else takes any free port, with a library of its own.
- The page has a manifest and icons, so a browser can install it as an app window while it runs.

## Addendum (2026-11-11): the fifth tool, view_folder (G4)

- `view_folder` pictures a folder of models on one contact sheet (`gcli sheet`), each part over its
  name, its number and its measured size, with a numbered index of paths, sizes in millimetres,
  parts, triangles and the name inside each file. It takes `path`, `recursive`, `max_files` (36,
  at most 144), `filter`, `sort` (name, or smallest to largest), `style`, `colour`, `same_scale`,
  `cell` and `columns`.
- Files are imported a few at a time: a third of the cores, at most four, a limit `render_view`
  shares. Each file is imported once however often it is asked for. After 90 s the sheet is drawn
  with what has come; the rest are listed and keep importing, so asking again shows them.
- It needs the native engine. Where there is none it says so, and `render_view` pictures files
  one by one through the page. Drawing a folder in the page, through the gallery's picture worker,
  is left for later.
- The launcher's cache gets a budget: `GEOMETRYVIEW_CACHE_BYTES`, else 4 GB. A cache file's time
  is its last use. A sweep 30 s after the last import removes the files used longest ago, down to
  80% of the budget, sparing any used in the last minute. Partial files from an import that died
  go once an hour old.
- No new dependencies.
