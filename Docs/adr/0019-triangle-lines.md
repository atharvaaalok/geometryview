# ADR 0019: Showing the triangles

Status: accepted (2026-12-04).

## Context

A mesh file is nothing but triangles, and how a STEP file's faces were tessellated decides how
they look. Until now neither could be seen: the only lines drawn were feature edges (creases,
borders and open edges, ADR 0009), which `findFeatureEdges` stores in the cache. A triangle's
interior sides were never stored or drawn.

The request was a toggle that shows every triangle's sides and hides them again. It applies to
every model: an STL shows its own triangles; a STEP file shows the tessellation the viewer made,
which gets finer as you zoom.

## Decisions

**1. The lines are drawn in the surface's own pixels, not as line geometry.**
- Each triangle inks a band along its three sides as it is shaded, from its barycentric
  coordinates. Nothing new is stored and the cache does not change.
- **Hidden lines stay hidden for free:** a line shows only where its triangle is the surface
  seen.
- **Why not lines:** drawing every side through the crease pass would be about 15M segments on
  the 10M-triangle STL, against 1.1M feature edges today, at about 1.6 ms per million (ADR 0009),
  and would need a new cache format.
- **Where they draw:** opaque surfaces, their back sides inside cut or opened parts, and the
  see-through shell. Not on ghosts, section caps (which are not mesh triangles) or the shadow.
- **Mixed under the creases:** the line is mixed into the shaded colour, and the tile resolve
  inks creases and outlines over it later. Ids, depth, picking, outlines and AO are unchanged.
- **In motion:** past the detail budget, the lines drop while the view moves, as edges and the
  shadow do.

**2. The line, its weight and the crowding fade.**
- Each side's distance in pixels is the barycentric coordinate over its screen gradient. Coverage
  is `saturate(width/2 + 0.5 − distance)`, so a shared side is drawn half by each triangle.
- **Width:** 0.6 pt (`kTriangleLinePoints`, `Engine/render/style.h`), never under one pixel.
- **Colour:** the style's ink at 45% of its alpha (`kTriangleInk`), so creases and outlines still
  lead. It applies in every style, Studio included.
- **Crowding:** where a triangle's altitude is under 4 px, its lines fade to 35% of their ink
  (`kTriangleCrowdedShare`), fully faded at 1.5 px, as the section hatch's crowded lines are. A
  10M-triangle mesh seen whole reads as a tint, darker where it is denser, and zooming in brings
  each triangle out.
- The constants live side by side in `Engine/shaders/geometry.h` and `common.wgsl`.

**3. Metal: a pipeline variant with `[[barycentric_coord]]`.**
- Function constant 10 (`kTriangleLines`) makes the surface and shell-front pipelines' line
  variants. The everyday pipelines are unchanged and cost nothing while the lines are off.
- `[[barycentric_coord, center_no_perspective]]` works after the mesh stage, whose vertices are
  shared within a meshlet.

**4. WebGPU: the corner in the index.**
- WGSL has no barycentric builtin, and the surface's vertices are shared through the index list,
  so each corner needs an index of its own.
- While the lines are on, the cull pass writes the wide 32-bit lists, with the corner (0–2) in
  bits 30 and 31. The line variant of the surface vertex shader masks it off, pulls the vertex as
  before, and passes a one-hot corner varying with linear interpolation. The other surface
  pipelines mask the corner off through an override constant.
- **Limit:** with 2 bits taken, the list holds 2^23 slots (`kCornerSlots`). Past that the lines
  are not drawn. No model a browser can hold comes near it, so the button is not disabled for it.
- **Costs, only while on:** wide indices (2× the list memory) and the corners' varying.
- Toggling re-plans the lists, as a scene change does.

**5. A fix found on the way: a wide list's chunk counts.**
- `chunkDraws` (`cull.wgsl`) took a chunk's end from the next draw's start whenever more than one
  chunk's worth of slots remained, which is wrong for a wide list (one chunk). Before, wide lists
  were used only past 131k slots, where the miscount over-drew degenerate indices and went
  unseen. The line mode uses wide lists for every model, where it drew nothing. It is now gated
  on `lists.wide == 0`.

**6. The toggle, everywhere.**
- A toolbar button beside See-through, lit while on, with the key W, View › Show Triangles on
  the Mac with a tick, a row in More, and a row in both shortcut sheets.
- Off at launch and not remembered, like the projection and see-through. It stays on as other
  files are opened in the window.
- **AI apps:** `render_view` and `open_in_viewer` take `triangles`; `gcli render` takes
  `--triangles`, and a 15th positional argument `triangles`, which the launcher uses.
- **C API:** `geo_engine_set_triangles`, and `GeoRenderOptions.triangles` at the end of the
  struct. `GeoLook` is untouched, so the gallery's pictures and the goldens do not change.

**7. What it costs** (`Docs/measurements/triangles/`, 2880×1800 on the M4 Max).
- **Off:** nothing. HEAD and the branch draw the same frames in the same time.
- **On, Metal:** within the noise on CAD models; +0.25 ms (3%) on the 10M-triangle STL.
- **On, WebGPU (Dawn):** +0.05 to +0.15 ms on CAD models; +1.1 ms (21%) and +115 MB of lists on
  the 10M-triangle STL.

## Consequences

- The tessellation can be checked in any style, at any zoom, from the app, the browser, the phone
  and an AI app, with no cost while it is off.
- The lines are as wide as a pixel allows: at a distance they become a tint rather than lines, by
  design.
- Tests (`Tests/unit/triangles_fixture.h`), run against both renderers: every interior side of a
  grid inked, pixels 4 px from every side unchanged, no lines through a box covering the grid,
  none on a section cap, and a dense grid tinted between 3% and 30%.
