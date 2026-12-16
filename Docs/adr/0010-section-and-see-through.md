# ADR 0010: Sections with caps, and see-through in three layers

Status: accepted. Spikes 6 and 7 pass.

## Sections

**Decision.** Up to six planes cut the model through hardware clip distances. A clip distance
costs nothing until it cuts a triangle, so parts the planes miss pay nothing. While a section is
open, closed parts stop culling back faces. A back face seen through a cut is exactly where the
view ray crossed the plane inside the solid, so the surface shader draws it as the cap, as
step_viewer does:
- the cap is the part's fill, hatched at 45 degrees in the coordinates of the plane the ray
  entered through;
- each body's tag varies the hatch's direction and spacing, and crosses every fourth, so cut parts
  side by side differ;
- surfaces that are not closed get no cap.

Clip distances live in a function-constant member of the mesh output, so pipelines without a
section carry none. Caps set the top bit of their tag, so the composite inks a cut face against an
uncut surface as heavily as a silhouette, as on a drafted section, while two cut parts side by side
keep the lighter part line. The planes are offered as a cut across each axis, at a fraction of the
model's bounds, removing either side.

**Spike 7, caps on 20 models with one and two planes: passes.** Twenty CADBench parts, picked
evenly from the medium and hard sets, were cut at x = 0.5, and at x = 0.6 with y = 0.4 from the
other side. Every cut showed a hatched cap, with no stray caps or holes. A cap keeps the depth of
the back face it is drawn on, not of the plane. Anything really in front of the cut still hides
it, and parts inside a cut housing show in front of its far wall.

**Amended (v0.1.1): caps by count, on the plane.** In assemblies the nearest back face is not
always the cut. Where part A's far wall touches part B, A's back face and B's front face lie at
the same depth. Flat contacts, such as a cover in a housing, z-fight. Round ones, such as a shaft
in a bearing, where two faceted cylinders interleave by a facet's sag, show B in stripes that turn
with the view. Where B's faceted face reaches a hair into A, B's back face can even be the nearest.
A depth bias cannot fix the round case without breaking thin walls. Drawing every back face on the
plane is wrong too: a far wall behind its own near wall is no cut.

So, after the opaque surfaces, two more draws of the closed parts:
- **Count.** Every closed surface behind the cut, whatever its depth, toggles its body's bit in a
  per-sample code. The plane at a pixel lies inside a part exactly when that part is crossed an odd
  number of times. Counting doesn't care which of two touching surfaces comes first. Closed
  definitions are watertight by construction: every edge is used by two triangles, and shared
  positions decode alike (ADR 0004). Which bit is a body's own is below ("Places").
- **Caps.** Back faces only, drawn where the lowest bit set is their own part's. Each writes its
  depth on the plane the ray entered through, so nothing behind the cut can win. The planes'
  depths across the screen are uniforms (`sectionDepths`), solved from the frame's own view
  projection. A pick on a cut face therefore lands on the plane.

Metal keeps the code in a tile attachment, read and written by programmable blending; the
caps read it too, and write `[[depth(greater)]]`. WebGPU has neither, so a pass of its own counts
into RGBA16Float targets by additive blending, and the caps read them as textures. Both draws come
after the opaque path, so its hidden-surface removal is untouched.

**Amended (0.17.3): places, so that bodies that overlap have their caps.** Until then the code was
the body's 7-bit tag and one bit for the total, which names a body only where it is the one body
there. Where two overlapped at the cut neither had a cap, and the opaque pass's drawing of their
far walls stood in for one. Where they also stood on a third body, its face showed through instead,
and the cut looked hollow (`board_mounts.step` again, from glint). That covers a great deal of what
people cut: copies or options drawn in place on a base, a revision laid over its part, an
interference beside a third part, a result in the part it lies in.

Now each body has a *place*, 0 to 31 (`render/ties.h`), and the code a bit for each. The bits left
set name every body that holds the point, however many, and the one in the lowest place is capped.

- **The order.** The earlier body in the file shows, as where faces tie (ADR 0009). But a body waits
  for those that lie inside it, by their boxes, which would show nowhere otherwise: a casting drawn
  without its pocket does not hide the result or the insert in it. Annotation layers' meshes go
  before every part.
- **Bodies that share space differ in place, and so do those that touch.** Two far walls meeting
  along an edge are at one depth, and could not say which of two bodies in one place the point is
  in. Bodies that don't come near each other share places, so few are needed: the 837-part pack
  takes 18, the motor 18, the gearbox 10, the racks one.
- **A body's place is past those of everything it shares space with that comes before it.** Along a
  long row of neighbours that would use them all up, and leave none for a housing that reaches every
  one. So past two thirds of them a body takes the least that still tells it from what it touches.
- **The targets.** Metal's attachment is R32Uint. WebGPU has eight places to a target and up to four
  targets; a scene whose bodies need few counts into few.

**A cap is never behind the plane.** It used to keep 1/1024 of the way back to its own depth, to
order the far walls of bodies in one place, and a wall or an edge of another body closer than that
showed through it in specks. Now it lies in front of the plane instead, by 1/8192 of its own stored
depth, which orders them as well, and by 1/64 of a pixel of the plane's tilt, since a wall clipped
at the plane is cut where its corners round to. On Metal each of a pixel's four samples has its own
depth, for the same reason.

**Lines stay behind a cut they lie behind.** An edge is lifted a point toward the eye (ADR 0009), so
one close behind the cut came through the caps: a dot where an edge of another body ran away from
it, a line where one ran along it. So the mesh and vertex stages end a line at the cut, and hold it
to half way between where it is and the cut, told at its middle. It bends where that begins to
matter, so the rest of a long edge keeps its lift. Only chunks of edges that come to the plane take
the extra vertices. An edge on the cut itself keeps its lift.

Not chosen: the line's depth from the fragment stage. It is the simplest, and exact, but then the
GPU cannot turn hidden lines away early. The cut 100k rack went from 4.0 to 5.0 ms on Metal, and
from 4.5 to 6.8 ms on WebGPU.

| Cut at x = 0.5, 1920 × 1200 | 0.17.2 | 0.17.3 |
|---|---|---|
| Metal, the 100k rack (fastest) | 4.05 ms | 4.45 ms |
| WebGPU on Dawn: the 100k rack, the 837-part pack, the 10M-triangle STL | 4.55, 1.43, 6.45 ms | 4.93, 1.49, 6.63 ms |

Uncut, both cost what they did. Placing the bodies is part of ordering them (ADR 0009): 14 ms in all
for the 100k rack, from 7, and 0.3 ms for the pack, from 0.15, when a file opens or a part moves.

Checked against the boxes themselves: nine scenes of three to thirty bodies, along the axes and
turned, 48 views of each, cut by one plane or two. Of 4.7 million pixels that a body holds, 3.5
million are held by several. 0.17.2 drew 3.1 million wrong; now none is, nor does any line show
inside a cap. WebGPU draws the same scenes as Metal does. Seven real assemblies, each cut four ways,
change only where bodies overlap and by specks along lines.

**Known limits:**
- More than 24 parts holding one point, or 8 annotation meshes, share the last place; those are then
  counted together, and where an even number of them hold the point they have no cap.
- Which of two bodies lies inside the other is told by their boxes. An L-shaped bracket whose box
  holds a pin beside it counts as around the pin, which matters only where the two really overlap.
- A body that waits for those inside it also comes after any it overlaps that were placed meanwhile,
  though it is earlier in the file than they.
- ~~A closed part with a face hidden or ghosted alone counts wrongly behind that face.~~ Since
  2026-11-16 such a part is opened (ADR 0007, "Parts opened by a face"): it no longer encloses
  anything, so it leaves the count and has no cap, and the cut shows its inside.

## See-through

**Decision.** T fades the outer shell over 0.7 seconds, after Colorfigures' layers, in one pass:

| Layer | How |
|---|---|
| Inner parts | Opaque, as usual. The opaque passes leave the shell out while it fades |
| The shell's far walls | Its back faces, opaque but mixed with the sheet at 0.5k. A viewport depth range of their own holds them just in front of the sheet, so they lie under the mechanism wherever they overlap it |
| The shell's nearest front faces | Into depth, then again blended at opacity 1 − 0.8k with depth equal and a one-shot stencil |
| Ink behind the shell | Creases, outlines and occlusion behind it are dimmed by its opacity in the tile resolve and the composite |
| The shell's outline | At the shell's opacity, but never weaker than 0.6k |

The stencil starts at zero and is incremented by the first front face to pass at each sample, so
later faces at the same depth fail. That is spike 6.

**Spike 6, double blending on coincident faces: passes.** A test draws a box whose every face has
a twin at exactly its depth, and compares it with a single box. No pixel differs. With the stencil
test disabled, 5,454 values differ, so the test does detect double blending.

**The shell is classified on the GPU.** The classification itself is step_viewer's, in
`render/shell.cpp`. A part is shell when all of these hold:
- it is mostly seen from outside;
- what it hides is mostly inner parts;
- it does a real share of that hiding;
- it encloses at least one part it hides.

Two kinds of name override this. Housings, covers and caps fade on weaker evidence. Gears, magnets
and other mechanism never fade. A second round, with the first shell left out, catches a second
layer such as a stator around its rotor.

The renderer gathers the counts. It draws 14 square views of occurrence ids at 160 pixels, then
peels each view with a pipeline variant that discards all but the nearest other part behind. The
result is the top bit of each occurrence's look index, so it costs no new buffer. On the PLE120
gearbox it takes 25 ms, once, when see-through is first asked for, and again when geometry
finishes arriving.

**Amended (v0.1.2): each separate assembly on its own.** Several assemblies side by side came out
unlike each one alone:
- Of five stepper motors in a row, the fifth's flange stayed solid.
- Of two belt axes, one plate faded and the other did not.

Everything was pooled over the whole scene: one camera framed all of it, neighbours in a row hid
each other in most views, and the share and hiding tests were fractions of the whole.

Now the parts are grouped first: those whose boxes, each grown by 1% of its own diagonal, touch or
overlap, directly or through others (`clusterParts`, a grid hash). Each group of two or more parts
is classified on its own, with views framed on it and every other group left out. That costs no
new buffer either: the group rides in a spare word of each occurrence's GPU record, and a frame
uniform names the group a view draws. The largest 16 groups are classified apart, any more
together. A lone part has nothing inside it and is skipped, so a 100,000-box rack costs nothing.

**Three rule changes, found by measuring:**
- **A third way to be shell.** A part qualifies if it is mostly seen from outside, wraps what it
  hides, and does at least a fifth of all the hiding, even when the inner parts are small beside
  it. The floor is a sixth of the round's occlusion threshold. A long motor's flange and cap
  around a shaft and two bearings cover inner parts with only 13-15% of their area, as does a belt
  axis's base plate, under its motor and pulleys.
- **Copies agree.** Copies of one shape in a group get one decision, by majority, with a tie
  fading them. Otherwise two identical bearings could differ by a pixel's worth of the threshold.
- **Exact bounds.** The `encloses` test uses each part's exact bounds once its geometry has
  arrived, not the structure's estimates, and the views draw geometry that arrived since the last
  frame.

**Results, after the change, the same alone as beside others:**
- every motor of the row: flange, rear cap and both bearing rings;
- both belt axes: base plate, rail and carriage plate;
- the drive: unchanged;
- the PLE120 gearbox: its input flange too, and a third bearing ring, while its carrier now stays
  solid.

`GEOMETRYVIEW_TRACE` prints each part's numbers. `GEOMETRYVIEW_SHELL_FILES` runs the test of
`Tests/unit/see_through_test.mm` on any cache files.

**Amended (v0.1.2): each sub-assembly on its own, too.** A belt axis's motor stayed solid, though
the same motor alone fades its flange, rear cap and bearing rings. Bolted to the plate, it is in
the plate's group, and beside the whole axis its numbers were too small. In round one the plate
did 61% of all the hiding, and the motor's rear cap covered inner parts with 13% of its area,
against the 15% its name allows. In round two the rail did 39%.

So after the separate assemblies, each level inside them is classified on its own too, from the
file's tree (`nestedGroups`). A level holds the largest assemblies of two or more parts that lie
wholly in one group and are smaller than it: the belt axis's guide, motor and idler, then the
motor's stator and bearings. Each level runs the same two rounds, reusing the group word and
uniform. A part is shell if any level finds it so. A level's second round leaves out everything
found so far.

**Bounds:**
- A level is classified whole or not at all, so copies of one assembly always come out alike.
- Descent stops after 4 levels inside the groups, or before the sub-assemblies classified would
  pass 64.

**Names:** an unnamed body now goes by its part's name. One part of four planet gears is four
unnamed bodies, and only the part's name says they are gears. Judged alone in its stage, each
planet wrapped its bearing and would have faded.

**Results, after the change:**
- the belt axes: the motor's flange, rear cap and bearing outer rings, and the idler's wheel, as
  well as before;
- the motor row and the drive: unchanged;
- the gearbox: also its clamp ring, one inner ring and two cages, with gears, carriers, pins and
  balls solid.

**Amended (v0.1.2): glass where nothing covers anything.** In a file of parts that cover
nothing, such as a row of nuts, T found no shell and did nothing, which read as broken. Now, when
classification finds no shell anywhere in the file, every part is marked shell, and the whole file
fades as a housing does: faint front faces over far walls, bores and pockets. This is all or
nothing for the file. A loose bolt beside a motor stays solid, since the motor's case is found.
The three layers draw an empty opaque pass correctly, on the Mac and in the browser, with or
without a cut.

## Deferred

- **Per-part override.** The plan has a per-part override of the shell, with a tree action or G
  holding it. Not built yet. The classification is the only source for now.
- **See-through of every part.** step_viewer's "see-through all", six layers peeled, is not built.
  The plan lists only the shell mode.
- **The section gizmo.** The plane is not drawn in the view. The card's sliders and the cut itself
  show where it is.
- **A union of cuts.** Removing only where every plane cuts, as for a quarter cut-away, needs
  discard and is not built. The cuts offered remove everything any plane cuts.
