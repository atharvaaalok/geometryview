# Links and embedding

The viewer in a browser opens what its address names: a model, and annotation layers over it with
an item in focus. A page of the viewer's own site can show it inside itself, embedded. Both since
0.16; `import`, `model` and `sample` are older.

Both work wherever the viewer is served: from your own site (below), from the launcher
(`npx geometryview`), and on [geometryview.github.io](https://geometryview.github.io/) for what
that site holds. Why they are built so: [ADR 0024](../adr/0024-links-and-embedding.md).

## A link to a model and its layers

    /viewer/?import=/examples/mount.step&layer=/examples/mount.annotations.json&focus=n1

| Parameter | What it names |
|---|---|
| `import` | A STEP or STL file (`.step`, `.stp`, `.stl`), imported as a file the person opened would be. |
| `model` | A cache file: `model=parts/motor` opens `parts/motor.geoblob`. |
| `sample` | A sample by its `id`, where `samples/index.json` beside the page lists some (below). |
| `layer` | (0.16) An annotation layer ([annotations-1.md](annotations-1.md)), shown over the model once it is in, as a layer file opened with it shows. Repeat it for more: each is a layer of its own. |
| `focus` | (0.16) An item's `id`, focused once its layer has shown, as choosing it in the Annotations list focuses it: framed, cut and carded as its `view` says. The first of the link's layers that has the item holds it. |
| `card` | (0.17) `folded`: the focused item's card shows folded to its head, its tone, layer, place and title, as its fold button folds it ([annotations-1.md](annotations-1.md), The detail card). The person opens it with the same button, or by its head; it stays as they leave it from item to item. Anything else, or none, shows it open. |
| `fixtures` | The folder the paths are read from: `fixtures/` beside the page, unless named. |
| `embed` | (0.16) `1`: shown embedded, inside a page of the viewer's own site (below). |

**Paths are read as links from the fixtures folder:** relative to it, or from the site's root with a
leading `/`, as `import=/examples/mount.step`. Write them from the root, so they don't depend on
where the viewer is. Percent-encode what a URL would misread: a space as `%20`, `&` as `%26`, `#` as
`%23`.

**From the viewer's own site alone.** A model or layer is read from the page's own origin: its
scheme, host and port. One that leads anywhere else, by `fixtures`, a whole address, a path
starting `//`, or the site sending it on elsewhere, opens nothing, and nothing is asked of that site.
The viewer says so: *This link names a layer on another site: GeometryView opens a link's layers
from its own site alone.*

**Limits.** A layer is at most 16 MB, as any layer is. A model may be as large as one the person
opens. A layer goes on the open file its `model` names, else the first; its `model.hash` says
whether it was written for this file ([annotations-1.md](annotations-1.md)).

**What the viewer says when it can't:** in its status card, and the model shows all the same.

| When | It says |
|---|---|
| A layer on another site | This link names a layer on another site: … |
| A layer the site doesn't have | mount.json could not be read: the site answered 404. |
| A layer past 16 MB | mount.json is larger than a layer can be (16 MB). |
| A focus no layer has | No layer this link names has an item n9. |
| A layer, but no model | This link names a layer but no model: name the model too, with import=. |
| A layer refused | What the engine said of it, as for a layer file opened. |

**A model a link opens is kept** in the browser, as one the person opens is, by its address and its
contents: opened again it shows at once, and changed on the site it is imported again. Add `fresh`
to forget it first.

### Samples

A copy of the viewer may list models to try in `samples/index.json` beside its page, as the hosted
site does. Its first page offers them, and `sample=<id>` opens one:

```json
{ "samples": [
  { "id": "mount", "name": "Bracket mount", "file": "mount.step", "size": 130231,
    "about": "A base plate, a bracket and a spacer.", "layers": ["mount.annotations.json"] }
] }
```

`file` and (0.16) `layers` are paths in `samples/`, on the page's own site. The layers show over
the sample once it is in, whether it was opened by a link or from the first page; a link's own
`layer` and `focus` come after them.

## Embedding (embed=1)

A page of the viewer's own site can show it in a frame:

```html
<iframe src="/viewer/?embed=1&import=/examples/mount.step&layer=/examples/mount.annotations.json&focus=n1"
        title="mount.step, in 3D" style="width: 100%; height: 520px; border: 0"></iframe>
```

**Framed by its own site alone.** With `embed=1`, a page of the viewer's own origin may frame it.
A page of any other origin can't: the viewer refuses to start there, and says so, with a link that
opens it on its own. Where its responses carry headers, the browser refuses it first:

| Served by | Embedded (`embed=1`) | Otherwise, as always |
|---|---|---|
| The launcher | `Content-Security-Policy: frame-ancestors 'self'`, `X-Frame-Options: SAMEORIGIN` | `frame-ancestors 'none'`, `DENY` |
| A static host, through the viewer's service worker | the same | the same |

Without `embed=1`, nothing changed: no page frames the viewer, its own site's included.

**What it shows:** the model and its layers; the file's name, with a button that opens the same
link on a page of its own, in a new tab; the Structure card, with Parts and Annotations, the focus
list, and how the rest shows around a focus; the focused item's card; and the toolbar: what a click
selects, hide, ghost and isolate, undo, see-through, triangles, section, style and colour,
projection, views, fit, and a picture of the view. The keys work while the frame has the focus.

**What it leaves out:** the Library, opening or dropping files, connecting folders, extensions (none
run, and there is no Extensions page), the launcher (a `token` is ignored: an embedded viewer is
never the one programs drive), and Recent. It adds nothing to the browser's history, so Back goes
back on the page around it. The Structure card opens where the frame is 1000 px wide or more, and
otherwise from the toolbar's first button; that isn't remembered. A style or focus context the
person picks is the site's, as on its own page.

**A small frame.** The focused item's card covers the right of the view, or on a phone its top,
and a few lines of body and some facts take a quarter of a small frame or more. Add `card=folded`
to show it folded to its head, a line and the title, for the person to open when they want the
rest:

```html
<iframe src="/viewer/?embed=1&card=folded&import=/examples/mount.step&layer=/examples/mount.annotations.json&focus=n1"
        title="mount.step, in 3D" style="width: 100%; height: 520px; border: 0"></iframe>
```

Folded on a phone, the card leaves the view below its head to the model, and the next item is framed
there. In a wider frame it keeps to the right, the item framed beside it, so opening it never covers
the item. Its button opens the card; the page around it needn't do anything.

**Threads.** In a frame, the viewer is cross-origin isolated only where the page around it is. STEP
files import on a pool of workers either way; a large STL file imports more slowly.

## Serving the viewer from your own site

The npm package's `web/` folder is the whole viewer, ready to serve as it is: 15 MB, nothing to
build. Take it from the package without installing it:

```sh
npm pack geometryview@0.16.0 && tar xzf geometryview-0.16.0.tgz   # package/web/
```

or from `node_modules/geometryview/web/` where it is installed.

- **Put it in a folder of its own,** as `/viewer/`, with your models and layers anywhere else on the
  site: `/examples/mount.step`. Not at the site's root among your pages: its service worker
  (`isolation-worker.js`) takes the folder it is in, and gives every page there the viewer's headers,
  `frame-ancestors 'none'` among them.
- **Any static host serves it,** GitHub Pages among them, with no headers set. The viewer's service
  worker adds the headers it needs to its own pages: the first time the viewer opens on a page of its
  own it reloads once, to be served through it; in a frame it doesn't, and the worker serves it from
  the next visit on.
- **What the host must do:** serve over HTTPS (or from localhost: WebGPU and service workers need a
  secure page); serve `.mjs` files as JavaScript, as module scripts must be; serve `.wasm` as
  `application/wasm`, or the engine starts a little slower. GitHub Pages does all three.
- **What a person needs:** a browser with WebGPU: Chrome or Edge, or Safari 26 or later.
- **What loads when:** the page, its engine and its fonts, about 3 MB, at once; the STEP importer,
  about 10 MB, when a STEP file is first imported. The browser keeps them.
- **To update,** replace the folder with a newer package's. The service worker updates itself, and
  imports kept from an older engine are made again.
