# Changelog

What each release changed, newest first. Releases before 0.11.2 are described in their notes on
[GitHub](https://github.com/atharvaaalok/geometryview/releases).

## 0.12.0 (unreleased)

### Changed

- **The hosted viewer is at https://geometryview.github.io/,** an origin of its own, from
  2026-12-07: what it keeps in the browser is no longer shared with other sites on
  atharvaaalok.github.io. The old address sends every page to the same page there. Models and
  extensions kept in the browser at the old address stay there: open or install them again.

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
