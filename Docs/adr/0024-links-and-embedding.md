# ADR 0024: Links to layers, and the viewer embedded in its own site's pages

Status: accepted (2026-12-09).

## Context

A site that documents or shares annotated models, such as a checker's rule pages, a simulation's
results or a design review sent by link, shows each model with its layer as still pictures. It wants
two things the browser viewer didn't do:

- **A link that opens a model with its layers and an item in focus.** A link could name a model
  (`import=`, `model=`) but no layer: layers showed only from a file opened with the model, or
  beside one in a connected folder.
- **The live viewer inside its own pages,** in place of a picture. The viewer refused every frame
  three ways: the page replaced itself with a link, and both the launcher and the page's service
  worker sent `frame-ancestors 'none'` and `X-Frame-Options: DENY`. Such sites are mostly static,
  with no say over their headers.

## Decisions

**1. A link names layers and a focus.** `layer=` (repeated for more) and `focus=` join `import=`
and `model=`; sample entries gain `layers`. A link's layer shows as a layer file opened with the
model does, once the model is in, each a layer of its own; the focus is that of the first of them
with the item, made once its report has come. Paths are read as links from the fixtures folder, so
`/examples/mount.step` names a file from the site's root. What a link can't show is said in the
status card once the model is in, where the import's progress doesn't take its place.

**2. From the viewer's own origin alone,** as a link's models already were. A layer is a model's
reading of what matters, and a page that pulled one from anywhere would let any site put words on a
person's screen under another site's name. One that leads elsewhere, by its path, `fixtures`, or a
redirect, opens nothing, and nothing is asked of that site. A site wanting another's model hosts a
copy of the viewer itself (decision 6).

**3. Embedding is asked for, and only by the viewer's own origin.** With `embed=1`, the launcher
and the service worker send `frame-ancestors 'self'` and `X-Frame-Options: SAMEORIGIN`; the page
starts only where every page around it is of its own origin. Without it, nothing changed. The
page's own check is what holds on a static host before its service worker is there, and in another
site's frame, where browsers keep the worker apart (storage partitioning).

**4. Embedded, the viewer is the site's view of its model, not the person's viewer.** It keeps the
view, the Structure card with Parts and Annotations, the focused item's card and the toolbar's ways
of looking: style, section, views, pictures. It leaves out:
- **the Library, opening and dropping files, and Recent:** what it shows is the link's;
- **extensions:** they are the person's, kept for an origin they chose to install them in, and
  their frames would need what an embedded page can't give (COEP through its worker);
- **the launcher:** a `token` is ignored, so an embedded viewer never becomes the one programs drive;
- **the browser's history:** each step of the viewer's would be Back on the page around it.

The masthead offers the same link on a page of its own. The Structure card opens where the frame
is 1000 px wide or more, and that isn't remembered: it would change the site's own viewer page.

**5. A link's model is kept by its address and its contents.** Kept imports were keyed by name and
size alone for links, as fixtures. A site's model changes under the same name, at times with the
same size, and a stale import under a new layer would resolve its targets wrongly. The key now takes a
SHA-256 of the file, and its address; the file is dated as the site dates it.

**6. A site serves the npm package's `web/` as it is, in a folder of its own.** It needs no build
and no headers. It must be in its own folder, as `/viewer/`: the service worker's reach is the
folder it is in, and it gives every page there COOP, COEP and `frame-ancestors`.

## Consequences

- **Another site can't embed or link layers into the hosted viewer** at geometryview.github.io; it
  hosts its own copy (15 MB). Decided against a list of allowed ancestors: a static host can't keep
  one, and the hosted site would have to keep one for everyone.
- **In a frame the viewer is cross-origin isolated only where the page around it is,** which its
  own headers can't change. STEP files import on a pool of workers either way; large STL files
  import more slowly. The page doesn't reload in a frame to be isolated, as it would bring nothing.
- **Settings are the origin's:** a style the person picks in an embed is the site's viewer's too.
- Tests: `Launcher/test/page.test.mjs` (links, embedding on a static host and under the launcher),
  `web.test.mjs` (headers), `beside-layers.test.mjs` (a link's layer keys).
