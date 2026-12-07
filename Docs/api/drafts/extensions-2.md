# The GeometryView protocol, version 2 (outline)

`geometryview.api/2`: what an extension can do, from inside the viewer or outside it. **An outline
for ADR 0023, accepted:** names and shapes may still change as each milestone makes its part the
reference, and nothing here is built yet.

Everything in [protocol-1.md](../protocol-1.md) carries over unless this says otherwise: JSON-RPC
2.0, millimetres in the files' frame, points on the view from its top left, nodes as `{document,
node, path}`, the limits and the errors.

## Connecting

| Runtime | How | Who it is |
|---|---|---|
| Outside | `ws://127.0.0.1:<port>/client`, `hello` with the token, `protocols: [2, 1]` | Named by its `hello`, or by `GEOMETRYVIEW_PROGRAM` when the launcher started it |
| Inside | The module runs in a Worker, in a frame with an origin of its own (ADR 0023, decision 4); its `self` receives a port, which the runtime's library wraps as the same client | Its manifest's `id` |

The capability report gains `groups` (those of the table below the viewer offers), `hooks` and
`permissions` (what this extension was granted).

## Scene

Built in X10, with `scene.mesh` besides: [protocol-2.md](../protocol-2.md)'s Scene section is the
reference.

| Method | Params | Result |
|---|---|---|
| `describe`, `structure` | As version 1 | As version 1 |
| `scene.box` | `{nodes}` | `{min, max}` of each, placed as shown |
| `scene.faces` | `{node}` | `[{face, area, normal?, kind}]` (`kind`: plane, cylinder, … where the file says) |
| `scene.at` | `{x, y}` in points | As `pick`, with the `point` on the model and its `normal` |
| `scene.distance` | `{a, b}`, two targets | `{distance, from, to}`, the nearest points |

## Appearance

Each call returns a handle; `appearance.clear {handle}` undoes it, and all of an extension's go when
it is disabled. The person's own state (hidden, ghosted, selected) is never written.

| Method | Params |
|---|---|
| `appearance.set` | `{targets, colour?, opacity?, hidden?, lit?, tone?}`: targets as layers name them; `colour` as `#rrggbb` or `#rrggbbaa` |
| `appearance.field` | `{node, values, map, range?, legend?}`: one scalar a vertex of the node's cached mesh, shown through `map` (`viridis`, `coolwarm`, `turbo`, or a list of stops); `legend {title, unit, where}` |
| `appearance.clear` | `{handle}`, or `{}` for all of this extension's |

## Drawing

`draw.set {id, items}` replaces the drawing `id` with `items`; `draw.clear {id}` removes it.

| Item | Fields |
|---|---|
| `line` | `points` (two or more), and a look |
| `point` | `at`, `size` in points, `shape` (`disc`, `square`, `diamond`, `cross`), and a look |
| `mesh` | `positions`, `triangles`, `edges?` (`crease`, `all`, `none`), and a look |
| `text` | `at`, `text`, `size` in points, `align`, `offset` in points, `layout` (`service` to let the label layout place it, `fixed` to keep it where given) |
| `image` | `at` or a view rectangle, a PNG in base64, `size` in points |

**A look:** `colour` or `tone`; `opacity`; `width` in points; `pattern` (a role's name, or a dash
list in points); `hidden` (`hide`, `faint`, `dashed`, `over`); `anchor` (`model`, or `view` for
points from the top left); `frame` (a node, to draw at each of its placements). Any not given are
the style's.

## Text

| Method | Params | Result |
|---|---|---|
| `labels.layout` | `{pins: [{at, label, tone or colour}]}` | `{id}`: laid out with every other label on the view, each frame, as the kit's are |
| `labels.clear` | `{id}` | `{}` |

## Views

| Method | Params |
|---|---|
| `camera.get`, `camera.set`, `camera.frame`, `section` | As version 1 |
| `views.set` | `{id, rect?, corner?, camera or {at, size}, caption?}`: an extra view, drawn by the engine, as a detail view is |
| `views.clear` | `{id}` |

## Events

Version 1's, plus:

| Event | Params |
|---|---|
| `pointer` | `{kind: down, move, up, x, y, buttons, modifiers}`, `move` only while subscribed and at most once a frame |
| `key` | `{key, modifiers}`, for keys it declared only |
| `frame` | `{time}`, at most once a drawn frame, only while subscribed |

## Hooks

`hooks.set {points}` registers for hook points its manifest contributes. The viewer then sends
requests, which the extension answers within the deadlines of ADR 0023, decision 3.

| Request (viewer to extension) | Params | Answer |
|---|---|---|
| `hook.hover` | `{under}`: as `hover`'s event | `{light: [{targets, colour?, opacity?}]}`, or `{default: true}` |
| `hook.click` | `{under, modifiers}` | `{select: targets}`, `{none: true}` or `{default: true}` |
| `hook.card` | `{selection or item}` | `{title?, rows}` (rows as panels'), or `{default: true}` |
| `hook.contextMenu` | `{under}` | `{items: [{command, title}]}`, added to the viewer's |

## UI

`commands.set`, `panels.set`, `panels.clear` as version 1. HTML panels, as built in X6
([protocol-2.md](../protocol-2.md), "HTML panels"):

| Method | Params |
|---|---|
| `html.show` | `{id, title, html, where, height, width}`: the page as text, or `{id}` alone for one its manifest lists (built in X7); beside the view or as a sheet |
| `html.hide` | `{id}`, or `{}` for all |
| `html.post` | `{id, message}`; the panel's page receives it, and posts back as `html.message {id, message}` events; `html.closed {id}` when the person closes it |

## Storage and packages

Built in X7: [packages.md](../packages.md) is the reference.

| Method | Params |
|---|---|
| `storage.get` | `{keys?}` |
| `storage.set` | `{values}`: 1 MB an extension at most |
| `package.read` | `{path}`: a file of its own package, `{bytes, size}` |
| `programs.list`, `programs.start`, `programs.stop` | `{id}`: the launcher's, for its own token's clients |

## Extensions (the viewer's own, for the Extensions page and MCP)

| Method | Params | Result |
|---|---|---|
| `extensions.search` | `{query}` | Entries across the person's catalogues, each with its catalogue and whether GeometryView checked it |
| `extensions.list` | `{}` | Installed: `{id, version, enabled, order, permissions}` |
| `extensions.propose` | `{id, version?}` | Shows the install sheet; answers `{installed: true or false}` once the person chose |

Only the viewer's own UI and MCP reach these, never an extension.
