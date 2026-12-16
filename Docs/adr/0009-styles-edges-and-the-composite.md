# ADR 0009: Styles as data, feature edges from topology, ink in the tile resolve

Status: accepted. Spike 8 passes on Retina displays. **Spike 10 fails its target**, and the cost
it measures is affordable for now; see below.

## Decisions

**Styles and colour modes are data.** The five styles (Illustration, Metal, Clay, Blueprint,
Technical) and four colour modes (Material, Parts, Mono, File) follow step_viewer's. A style is one
table row in `render/style.cpp` that becomes a block of shader uniforms. A colour mode decides a
*look* for each body: a material read from its name, a place in a colour cycle, a file colour or a
neutral. Looks are deduplicated, so the GPU holds three palette texels per distinct look and a
16-bit look index per occurrence. A style change rewrites a few hundred bytes. A colour mode change
rewrites the indices, 2 MB for a million parts. Flat bands and the physically lit studio are
function constants, so neither pipeline carries the other's branches.

**Feature edges come from mesh topology, at import.** The packer finds them for STEP and mesh
files alike, without asking OCCT. Only triangle sides that no other triangle shares by vertex index
can be on an edge, because sides inside a face share their vertices. Those sides are welded by
their packed grid positions, exactly what the GPU draws. An edge is classified by the normals on
its two sides:
- **Crease**: the normals differ by more than 15 degrees.
- **Smooth**: they agree. Inked only around a highlighted face, and as the rim of a hidden or
  ghosted face (addendum of 2026-11-16). On a STEP part, drawn lightly everywhere as a tangent
  edge (addendum of 2026-12-05).
- **Seam**: they agree and both sides are one face. Dropped.
- **Boundary**: there is only one side.

Segments are chained, so dashes run on across them, and stored in chunks of 32 with bounds, in
cache format version 4.

**Edges are screen-space quads in one mesh threadgroup per chunk.** Coverage goes to a memoryless
ink attachment with MAX blending, so quads that overlap at a joint never ink twice. Each segment
reads its two faces' state, so ghosts get dashed lines, 4 points on and 3 off along the true arc
length, and hovered or selected faces get a heavier highlight.

**Ink is applied in the tile resolve that ends the main pass.** That dispatch already reads every
attachment to copy sample 0 out for picking. It now also inks every sample. A ghost's tag in front
of a sample dims the creases behind it, as the ghost's skin would have. The overlay, drawn before
the resolve, takes away the ink beneath it.

**Outlines come from 8-bit body tags.** Each surface writes `1 + occurrence mod 255` for its body
to a memoryless attachment: red for solid bodies, green for ghosts in front of them. A composite
pass after the main pass searches each pixel's neighbourhood for:
- **Silhouettes**: a tag meets the background.
- **Part lines**: two tags meet.
- **Folds**: a step in depth within one body.
- **Ghost outlines**: the same search on the green channel.

It blends as ink plus colour times alpha, so it needs no copy of the colour. Ambient occlusion and
print texture go through the same alpha. Two bodies whose indices differ by a multiple of 255 share
a tag, and an outline between them is lost if they touch.

**Ambient occlusion and the cast shadow run at half resolution.** AO is a compute pass over the
resolved depth, run only in Metal and Clay. The shadow is the surface pass again, specialised to
flatten solid faces onto the ground along a light that follows the camera. The sheet then samples
it with a tent or a disc.

## The 120 ms finding

On a rack of a million box parts, adding edges took the GPU from 8 ms to 120 ms per frame. Edges
alone cost about 1 ms, and so did the ink apply alone; together they cost 112 ms more. The cause
was a full-screen draw that read the ink attachment back, after a million meshlets in the same
pass:

| Ink applied by | GPU per frame, 1M parts, Illustration |
|---|---|
| Full-screen draw reading the ink attachment, mid-pass | 120 ms |
| Tile dispatch, mid-pass | 16.3 ms |
| The tile resolve that ends the pass | **11.8 ms** |
| No edges at all | 10.6 ms |

The cause on the GPU was not investigated further. **Rule:** in the main pass, nothing may read
tile memory between the geometry and the resolve.

## Results

Release build, built-in display at 120 Hz, 2880×1800 pixels. GPU time is the mean per frame from
Metal's commit feedback over a scripted drag, hover and click.

| Fixture | Style | fps | GPU per frame |
|---|---|---|---|
| 13S4P pack, 837 parts | Illustration | 119.3 | 4.2 ms |
| Same | Metal (with AO) | 119.2 | 3.8 ms |
| Same | Technical | 119.3 | 4.3 ms |
| Rack of 100k parts | Illustration | 118.1 | 4.7 ms |
| Same | Technical (no shadow) | 118.0 | 4.0 ms |
| 10M-triangle STL, 1.1M crease segments | Illustration | 119.0 | 6.75 ms |
| Same, edges left out | Illustration | 119.3 | 5.1 ms |
| Rack of 1M parts | Illustration | 89.8 | 11.8 ms |
| Same | Technical (no shadow), edges left out | 119.3 | 7.9 ms |

Other measures:
- **Import**: finding edges adds 0.1 s to the 10M-triangle STL, which now takes 1.5 to 1.6 s in
  all. A large mesh finds its edges while its meshlets are built. The hard 52.7 MB STEP file
  spends 58 ms on edges.
- **Memory**: the new targets add 13 MB at 2880×1800: tags (RG8) plus half-resolution occlusion
  and shadow (R8). The ink attachment is memoryless.
- **Allocations**: zero per frame, under Metal API and shader validation.

**The shadow pass costs about 2.8 ms at a million parts**, a second pass over all geometry. That
makes 90 fps where M3 had 118 in the default style. Below 100k parts it does not show. A level of
detail for the shadow is left to M8.

## Spikes

**Spike 8, ink quality from sample-0 data: passes on Retina.** Outlines come from single-sample
tags and depth, with coverage from distance, so their position is quantised to whole pixels. At 2x
this is not visible in the golden images or the app. It was not checked on the 1x external display,
where shallow lines may show steps. The fallback, jittered accumulation at idle, is not needed yet.

**Spike 10, 5M edge segments in at most 1 ms: fails.** On the 10M-triangle STL, 1.1M segments in
view cost 1.6 ms, about 7 ms for 5M if it scales linearly. The cost is affordable: that model still
runs at 119 fps. Three things keep it bounded:
- edge chunks under 3 pixels in radius on screen are left out, since they could only blot a part;
- hidden edges fail the depth test before shading;
- the edge pass runs once, not per style.

The plan's fallback is to cull lines by visibility. The cheapest form drops an edge when both of
its faces face away. That needs the other face's normal in each segment, a format change, so it is
left to M8 with the other performance gates.

## Differences from step_viewer

- **Wobble**: it moves outlines and edges, which are sampled through it, but not the fills beneath
  them. An ink line covers a fill's edge at the amplitudes offered.
- **Ghosts**: a ghost dims solid outlines and occlusion behind it by its own alpha. step_viewer
  instead sorts every layer by depth.
- **Ghost outlines while the ghost tool is held**: ghosts then write pick ids, but outlines read
  tags, so they do not change.

## Addendum: Studio, and lines a style can leave out (2026-11-08)

A sixth style, **Studio**, draws polished metal under studio lights on a dark sweep, after a
product shot the user shared. It is the physical studio with other values, plus three switches the
renderers lacked (`Docs/measurements/p8/p8-studio.md`):
- **Lines a style can leave out, and pay nothing for.** A crease width of 0 used to draw every
  crease as a faint 1 px line, since a segment's quad is half its width plus a pixel. Now the
  inked bit needs a width, the crease pass runs only while something is selected or hovered, and
  then the object stage (Metal) or the edge cull (WebGPU) keeps only those occurrences. The
  composite's outline search and fold are a pipeline variant, left out when a style has
  neither; at zero width the search adds nothing, so the variant is exact.
- **The fold, ghost lines and a metal's diffuse share are style values**, where they were
  constants (0.85, the crease width, 0.4). The five styles carry those constants, and their
  goldens are unchanged to the pixel.
- **A dark sheet is a style's property** (`geo_style_on_dark`), which the overlay, the Mac
  masthead and the web chrome read, rather than each checking for Blueprint.

Studio's frame costs a third to three fifths of Metal's: 2.72 against 4.36 ms on the rack of 100k
parts and 2.92 against 6.75–7.61 ms on the 10M-triangle STL, on the Mac at 2880×1800.

## Addendum (2026-11-09): how far an edge moves toward the eye

An edge lies on its own faces exactly, but on a curved face the facets beside it can sit in front
of it, by up to the tessellation's chord error, and a line has width, which a concave crease's
faces cut into. So every edge moves toward the eye before its depth test. It used to move by
`max(2 × the scene's coarsest tolerance, 2 points of depth)`. Both were too much:

- The tolerance is 2e-4 of the *whole assembly's* diagonal: 4.8 mm on the 1M rack, whose boxes
  are 4 mm wide and 2 mm apart. The edges of boxes behind showed through the boxes in front, as
  lines across their tops and stubs at their feet. It also stayed at the coarsest level after
  refinement.
- Two points of depth, zoomed out, is several millimetres: the 100k rack's column turned to ink.

Now an edge moves by `max(its definition's lift, 1 point of depth)`:

- **The lift** is twice the definition's own chord error, the coarsest tolerance halved for each
  level it has been refined to, so it shrinks as the part gets finer; and nothing for a definition
  whose faces are all planar (`kDefinitionFlat`, set at import when every face's vertex normals
  agree), which tessellates exactly. Flat definitions are not refined either: re-meshing them gives
  the same triangles. The flag made the cache format version 5; older caches import again.
- **One point** covers most of a crease line's width across a concave crease, and depth
  precision. On demo_drive, PLE120 and the U8II motor, visible creases keep 97-99.7% of the ink
  they had at two points; what they lose is a pixel off one side of a concave curved crease.

`edge_leak_test.mm` and the matching case in `webgpu_test.mm` render a small box wholly behind a
large one in an assembly 20 m across, and require nothing of it to show through. With the old
offset, 864 pixels did. The definition's lift is one more float in its record, already read for
each segment; the edge pass costs what it did, and the flatness check costs the importer nothing
measurable (it stops at the first curved face).


## Addendum (2026-11-12): the chord lift only where one face meets the edge

The lift above was still too much for a part thinner than it. The TF-1 turbofan's fan blades taper
to nothing at their leading and trailing edges, and its level-0 lift is 0.63 mm: zoomed in, slivers
of each blade's far outline showed through the blade beside the near one.

An edge is found in its faces' own triangles (`Import/mesh/edges.cpp`), so a segment between two
faces lies on both exactly; only a segment with a face on one side can have facets beside it sitting
in front. The chord lift now applies only to those (`rawB == kEdgeNoFace`, in `edges.metal` and
`edges.wgsl`); a segment between two faces moves by the 1-point floor alone.

- `thin_tube.step` (Tests/data) is a tube with a 2 mm wall in an assembly whose lift is about 8 mm.
  Before, its foot's inside circle showed through the wall; `edge_leak_test.mm` and its twin in
  `webgpu_test.mm` now require nothing above the foot's outline. Both fail before the change.
- Ink kept, at level 0, Technical, 1600 × 1100: demo_drive, PLE120, the U8II motor and the turbofan
  whole are unchanged to the pixel; cut views move about 200 pixels of 35-130 thousand each way;
  zoomed into the fan, 135 pixels of far outline are gone.

Most of what showed on the fan was not the lift, though: at level 0 its chord error, 0.31 mm, is
more than half a blade's thickness near its edges, so the two sides' facets cross there, and the
outline jumps between the near side and the far, a zigzag of stubs. Each refinement level halves it;
by level 2 the blades are clean. A part thinner than twice its chord error is drawn this way until
refined, as in any tessellating viewer; the showcase's blades now keep a finite edge (0.8 mm), as
real ones do.

## Addendum: a clear sheet (2026-11-11, ADR 0017)

The composite writes two sources: ink, and the colour beneath times what is kept of it. Blending
with them leaves every opaque frame as it was, and with the sheet's alpha at 0 a frame comes out
premultiplied: the part, its lines and its cast shadow, for the gallery to lay on its own sheet.
The 20 goldens did not change.

## Addendum (2026-11-16): the rim of a hidden or ghosted face

- **A smooth edge with one side solid and the other hidden or ghosted is inked as a crease.** It
  is the border of what the face opened (ADR 0007, "Parts opened by a face"): a doll's shell
  beside its hidden outer face, a fillet beside a hidden top. Before, that border was drawn only by
  the composite's outline where the depth jumps, a lighter grey, and not at all where it does not.
- **In a part ghosted whole as dashed lines**, a smooth edge between a ghosted face and a hidden
  one is dashed, the same way.
- Measured on a box whose top is two faces meeting smoothly: with one half hidden, 0% of the seam
  was as dark as a crease (1% with it ghosted; the outline's grey is about 60), and now all of it
  is. In a Lines ghost with one half hidden, no dash fell on the seam, and now 60% of it is
  marked, its dashes and gaps. Metal and WebGPU agree to the pixel.

## Addendum (2026-11-16): a ghosted face keeps its skin

- **A face ghosted alone has a skin in every ghost style.** With ghosts as Lines, a ghost's skin
  is transparent, and a single ghosted face's rims are ordinary creases, since the faces beside
  it are solid: it looked exactly hidden. A part ghosted whole keeps Lines as before, its dashed
  edges and outline. As Proto Godela found, a ghosted face may look unlike a ghosted part.
- The vertex stage sets `kFlagFaceGhost` (0x20) on a face ghosted while its part is not, and the
  ghost pass gives it the style's ghost alpha. The fragment's state mask is `0x07`.
- **Only a skin dims what is behind it.** A ghost's green tag carries `kTagSkin` (0x40) when it
  has one, its body running from 1 to 63 below it; the cap bit is kept. The tile resolve (creases)
  and the composite (outlines and occlusion) dim behind `kTagSkin` or the shell, where they used
  to dim behind any ghost: the composite dimmed outlines behind a Lines ghost though nothing was
  drawn in front of them. Two ghosts whose indices differ by a multiple of 63 share a tag and
  have no outline between them.
- Measured on a box with its front face ghosted alone, as Lines: 5% of the face's pixels differed
  from the face hidden; now all of them do. Behind a box ghosted whole as Lines, 51% of the dark
  ink kept its darkness; now all of it does. The 20 goldens did not change.

## Addendum (2026-11-16): no face covers a line lying on it

On a linear bushing's housing, the lines along its top's grooves (1.5 mm deep, 45-degree walls)
were whole from one angle and stopped partway from another. Two causes, both measured on
`Tests/data/groove_block.step`, a block with the same grooves, drawn from 396 directions in ortho
and in perspective close to the grooves (`crease_test.mm`, and its WebGPU twin in `webgpu_test.mm`):
for every crease, where nothing nearer covers its middle, ink must lie along 98% of it. Before,
206 creases of 792 views were short, the worst with none.

- **A segment reaching behind the camera was left out whole.** A straight edge is one segment, and
  close to a part in perspective its far end can be behind the eye; the edge stage dropped any
  segment with an end at w ≤ 0, so the line vanished from end to end. Now it is cut where it
  crosses the near plane (`edges.metal`, `edges.wgsl`).
- **A face beside a crease covered its line.** A line is a band, centred on the crease and lifted 1
  point toward the eye. A face rising toward the eye across the band, as a groove's wall seen
  steeply, covered the half over it, or all of the band where the wall is seen nearly edge on, as
  along the grooves from low down. Now, in the opaque pass only, every face is held back along its
  view ray by its own change in depth across the lines' reach: its slope to the view, from its
  normal and at most 8, times half the widest line plus the soft pixel (`lineReach`). Faces of
  other parts give way to a line only within that reach, under the outline drawn there; the edge
  leak tests (a box behind a box, the thin tube) pass unchanged.
- **From the normal, not the facet.** Hardware slope-scaled depth bias did the same from each
  facet's own slope, but where two parts' faces lie together, as a sleeve on a shaft, their facets
  differ, and near grazing the shaft lost to the sleeve's opened inside (ADR 0007). Vertex normals
  of both follow the same circle. The opened inside is held back half as far again, so the sink
  still decides.
- **Picking, outlines and occlusion read the depth as drawn**, before the hold: surfaces pass it as
  a varying and write it to the depth copy, since a fragment's own position carries the hold.

Goldens moved by a few dozen pixels each, lines a pixel more whole; the two section goldens by
about 1%, along the cut's outlines. Gallery pictures change with them: `kPictureDrawing` is 2, so
kept pictures are drawn again. GPU time, WebGPU on Dawn, alternating runs: the 100k rack 3.95 →
4.03 ms, the 10M-triangle STL 5.02 → 5.15 ms.

Left: where a wall is seen within a degree of edge on, the composite's fold check reads its
one-pixel sliver as a step and marks a dot beside the crease every few pixels.

## Addendum (2026-12-05): tangent edges on STEP parts, drawn lightly

On a bearing's rings, every border of a fillet was missing: it is a smooth edge, inked only when
its face was highlighted, so a ring's outline came only from the composite's tags and depth folds,
on one side of it and not the other. Selecting the face showed the whole loop.

- **A smooth edge between two of a part's surfaces is drawn as a tangent edge**, as CAD drawings
  draw them: thinner than a crease, at `kTangentWidthShare` (0.6) of its width but never under a
  pixel where creases are wider, and lighter, at `kTangentInk` (0.55) of its ink. Studio has no
  creases, so it draws none. The rim of a hidden or ghosted face is still a crease, a highlight is
  still a highlight, and a ghost of dashed lines leaves its tangent edges out, as hidden-line
  drawings do.
- **Only a STEP part's faces qualify.** A mesh's smooth edges are only where its triangles were
  grouped into faces for picking, and stay undrawn. The model says which it is:
  `kModelSurfaceFaces`, set by both STEP imports. Caches written before it are told by
  `kModelSourceIds` (every sliced STEP import) or a Body node (the whole-file import); no mesh
  import writes either (`SegmentView::facesAreSurfaces`). No cache file needs writing again.
- **The renderer marks each definition**: `kDefinitionTangentEdges`, the top bit of its flags on
  the GPU, its own and cleared from what the untrusted file says (`scene::Document::surfaceFaces`).
  The edge stage gives such a smooth segment the kind `kTangent`; its coverage, times the tangent
  ink, goes into the creases' channel, so where it meets a crease the blend's maximum keeps the
  crease, and the resolve is unchanged. `StyleUniforms` gains `tangent` and `tangentInk` in what
  was padding; it stays 432 bytes.
- **A body meshed in slices pairs its own edges as one meshed whole does**: on
  `Tests/data/tangent_block.step` (a filleted block and a ring, from
  `Tools/make_tangent_fixture.py`), a face per slice gives the same 912 smooth and 52 crease
  segments, and no boundary (`step_import_test.cpp`). The 7020A bearing, 25 bodies in 34 slices,
  has none either.
- Measured in `tangent_test.mm` and its WebGPU twin, in Technical: along the block's two front
  tangent edges, every sample is marked and none is as dark as a crease; with the fillet hidden or
  ghosted, every sample is. Before, none was marked. Six new goldens, `tangents-*.png`, and the
  gallery's pictures of the same fixture; the other goldens did not change. `kPictureDrawing` is 3,
  so kept pictures are drawn again with their tangent edges.
- Cost, on the PLE120 gearbox (4,126 tangent segments beside 32,446 creases), 2880 × 1800, lines
  on against off in the same build, three alternating rounds: Dawn's median GPU frame 0.98 →
  0.99 ms; Metal's fastest frames 1.17–1.18 → 1.18–1.19 ms, its medians within their noise
  (`Docs/measurements/tangents/tangents.md`).

## Addendum (2026-12-05): a mesh's noise joins the surface around it

On a scanned mesh, short dark strokes lay all over smooth walls. A mesh's triangles are grouped
into faces by the angle between neighbours (30°, transitively), so a scan became one large group
and thousands of small ones: spikes, pits, slivers and flipped triangles, each cut off by its own
steep sides. Every border is a candidate edge, inked as a crease wherever an end turns more than
15°, so each island drew a ring. The scan's 66,754 crease segments were all but 22 of them
around 14,587 islands; the 10M-triangle STL's 1.12M, 99.7%.

- **An island joins the group around it before vertices are split** (`absorbIslands`, in
  `growRegions` between the dense labels and `mergeSmallGroups`). An island is a set of touching
  groups each under `RegionOptions::islandTriangles` (128), together at most that many, whose
  outer sides all border one group (its host) at least 16 times its size, and none of whose sides
  is open or shared by more than two triangles. It takes the host's number, so its border is no
  border, its vertices are shared with the host's, its normals are smoothed with them, and it is
  picked as the host. 0 turns it off.
- **A CAD tessellation's small faces stay.** A cap of a fine cylinder, a fan of a few triangles in
  a wall many times its size, has the same shape. What tells it from noise is that it is flat:
  an island where at least 3, and a quarter, of its inner pairs of triangles lie in one plane
  within 0.25° keeps its own number. Noise is never that flat. On OCCT's CAD sample STLs, five
  of ten are unchanged; `bearing` loses 112 crease segments that were dashes off any feature,
  and `propeller` 32 around slivers; outlines all stay.
- **An island on a sheet's open side, or larger, or on a part not 16 times its size, stays**:
  there it may be a feature, a tab or a small part of a small part.
- **Cheap**: the edge matching counts each edge's uses in its own partitions, a byte per edge,
  and two passes over the small groups' sides find their neighbours, with no sort. 2.6 ms on the
  scan, 20 ms on the 10M STL, whose import time is unchanged within noise. Peak memory and the
  cache file are smaller (−70 MB resident, −24% on disk), since fewer borders split vertices.
- **Drawing is faster**: the 10M STL at 2880 × 1800, 5.43 → 3.53 ms a frame on Dawn, Metal's
  fastest 6.6 → 3.0 ms. Its old cache is kept as `test-models/cache/stl10m-islands.geoblob`, the
  edge pass's stress case, 1.12M segments.
- **STL files are imported again once**: mesh import revision 1 (ADR 0011). STEP files never mesh
  from triangles and keep their caches.
- Tested in `indexed_mesh_test.cpp` and `edges_test.cpp`: a spike and a flipped triangle on a
  sphere join it with no vertex split; with islands off, the spike is a face, as before; a spike
  on a sheet's open side, an island over the limit and one on too small a host stay; a flat cap
  inside a fine wall stays a face; a scanned cylinder's noise draws nothing but its caps' two
  loops; a chamfer between a fine wall and its cap keeps both its lines. Measured in
  `Docs/measurements/islands/islands.md`.

## Ties (2026-12-15): which body shows where faces of two lie in one plane

Three boards overlaid in one place, their tops in one plane (`board_mounts.step`, from glint, the
linter that asked), showed the area they share split along a triangle's diagonal, one board on each
side, with a jagged part line inked along the split. Copies of a part, two revisions of it, or a
result mesh on a part's own surface did the same. Over random views of such bodies, half to four
fifths of the shared pixels showed another body than the first.

Both faces come to one depth but for rounding, so whichever wins, wins by triangle. Two causes,
measured as the difference in stored depth between two ways of cutting one plane into triangles, in
units of 2^-24, median and worst of 200 views:

| | Orthographic | Perspective |
|---|---|---|
| Held back along the view ray, as above | 1.4, 3.7 | 246, 1,863 |
| Held back in stored depth, below | 1.4, 4.1 | 0.7, 1.9 |

In orthographic it is rounding alone. In perspective it was the hold for lines: each vertex slid
along its own view ray by an amount that is not linear in stored depth, so the same plane cut
differently was held back differently in between. Where the bodies are turned there is a third,
larger than either: each definition's positions are rounded to its own grid (ADR 0004), so the
planes themselves differ by up to a step of it.

**Decision.** The body that comes first in the scene shows over all of what it shares, and the
others give way to it:

- **The hold is taken in stored depth** (`heldBack`, in `surface.metal` and `surface.wgsl`), by as
  much as before, but the same all over a plane, or in proportion to its depth, so it stays linear
  across the screen however the plane is cut. In perspective that is
  stored depth's own slope, from the plane's distance to the eye. The limit on steepness is one for
  a whole plane, too (`FrameUniforms.steepAt`).
- **Each body has a rank** (`render/ties.h`): one past that of every earlier body it shares
  space with, by their boxes. Bodies that only touch share none, since the faces where they meet
  look opposite ways, and bodies alone share none: the racks' parts all keep 0. Boxes are generous,
  so in a compact assembly, whose parts' boxes reach into each other, most parts have a rank. But
  ranks count only neighbours, so few are needed: at most 19 in the 837-part battery pack, 45 in the
  121-part motor and 8 in the 89-part gearbox. (In 0.17.2 a rank was the smallest one free, so in a
  row of bodies each reaching only into the next, the third showed over the second.)
- **A rank is a step of depth precision** (`FrameUniforms.tieStep`): 4 units of 2^-24, at the
  largest of the numbers a position is worked out from. One was already enough in every view
  tried. It is also 1/1024 more of the hold, since normals of bodies turned differently are rounded
  apart. With the model whole in view, the two come to a fortieth of a pixel of depth a rank at the
  steepest, and far less at most angles.
- **Bodies that nearly coincide also give way along their normals** by the grid steps both are
  stored to: those whose boxes share a tenth of their union, as copies and revisions do. A label on
  a panel does not, so it never sinks into what it is on. No body gives way by less than an earlier
  one it shares space with, or rank and give would pull against each other and tear the shared face:
  a result flush with the top of a casting let into its base did, until 0.17.3.
- **Annotation layers' and extensions' meshes go before every part**, so a result mesh or a
  finding's region lying on a part's face shows, without a lift of its own.
- **In a cut, a closed part's far side is held back a little more than its slope asks**
  (`kFarSteeper`, as if 2 steeper). The opaque pass draws it until the cap covers it (ADR 0010), and
  a pixel of it showed here and there along an edge where it met another body's face at about the
  same slope. Until 0.17.3 no more than that was safe: where two parts overlapped at the plane
  neither had a cap, and their far sides stood in for one. Even this much let what was behind them
  show through. Now every point that a body holds has a cap (ADR 0010).
- **Where it is kept:** the top 24 bits of `GpuOccurrence.flags`, so no table grows and no binding
  is added. The five below them are the body's place in a cut (ADR 0010). Ghosts and the
  see-through shell break their ties the same way. Picking, outlines and occlusion read the depth as
  drawn, as before, and the body picked is the one seen.

Not chosen:
- **A fixed offset for each body, by its index or its tag.** There are 126 tags: at a step large
  enough for perspective, the last would stand behind thin labels and walls of the first, and
  bodies 126 apart would still tie.
- **The hardware's depth bias.** It works from each facet's slope, which the addendum of 2026-11-16
  left for the normal's, and ADR 0010 has why no bias can stand in for a cap.

**Results.** No pixel of 6.2 million in shared planes shows another body than the first, over views
from all round, straight on, close up and in perspective; bodies along the axes, turned, and 5 m
from the origin. Nor any of 395,000 on faces between 1 and 7.5 degrees of edge on. Metal and WebGPU agree,
and WebKit builds the pipelines.

| | Before | After |
|---|---|---|
| WebGPU on Dawn, 1920 × 1200: the 100k rack, the 1M rack, the 10M-triangle STL | 3.63, 5.64, 3.14 ms | 3.63, 5.65, 3.15 ms |
| The same cut at x = 0.5 | 4.59, 8.14, 4.57 ms | 4.53, 7.79, 4.58 ms |
| Metal, the same three | 6.64, 19.46, 2.47 ms | 6.67, 19.61, 2.48 ms |

Ordering the bodies is the engine thread's, when a file's structure arrives, when the last of its
geometry does, and when parts move: 0.3 ms for the 837-part pack, 14 ms for the 100,000-part rack,
half of it for their places in a cut. A sync that finds nothing placed changed costs 0.7 ms there.

Only the goldens of cuts changed, by 0.5 to 1.2%: lines along a part's back edges, drawn too thick
where its far side showed beside them, are as thick as the others, and a mesh cut where it lies in a
part's face has its whole cap. Seen whole, eight real assemblies from four sides changed by 0.01%
at most in orthographic and 0.1% in perspective. The gallery's pictures are the same, so
`kPictureDrawing` stays 3: a kept picture of overlaid parts keeps its seam until it is drawn again.

**Left:**
- **Curved faces cut differently**, as two revisions' cylinders with different lengths of arc, cross
  each other by their chord error, which no step of precision covers (ADR 0010 has why a larger
  bias is wrong). Copies of one part are cut alike, and tie cleanly.
- **A small part let flush into a much larger one, both turned from the axes.** Their boxes share less
  than a tenth, so they are ordered but do not give way by their grids' steps, which are far larger
  than a rank: 4 in 10 shared pixels still show the wrong one. Along the axes none does. Giving way
  there too would add up over the many parts inside a machine's housing, and could sink a thin
  label or foil into what it is on.
- **Beyond 67 million box tests**, as tens of thousands of bodies all in one place would need, the
  rest keep rank 0, and a body past rank 255 takes the least that tells it from its neighbours.

Tested in `ties_test.cpp` (the order), `ties_gpu_test.mm` (every pixel's body, a thin label, and no
ink inside a shared area, whole and cut), `webgpu_test.mm`, and the `flush` goldens.
