# ADR 0007: Two-level face state, and packed batches for many small parts

Status: accepted. Measured on the M4 Max at 120 Hz, release build.

## Context

M3 adds hiding, ghosting and selection at face, body or part level, with undo, and an assembly
tree with search across several open files. Its exit criteria were a 100k-row tree at display rate,
a 1M-row spike, search within a frame, and hiding and undoing a million faces in under 1 ms.

## Decisions

**Face state in two levels.** Each occurrence has one word of flags and a page offset. Only an
occurrence with a face-level change gets a page of one byte per face; every other occurrence points
at a shared page of zeros. Hiding a part writes one word per occurrence, whatever its face count.
The renderer uploads the arrays only when their version changes.

**Hiding without discard.** The mesh stage moves every vertex of a hidden face to one point outside
the view. Faces never share vertices, so this removes exactly that face, keeps the opaque path free
of discard, and needs no per-primitive data, which ADR 0001 measured at +61%.

**Ghosts in their own pass.** Ghosts draw after everything opaque, blended, testing depth without
writing it. They write pick ids only while the ghost tool is held, so clicks normally pass through
them and a held G click restores one.

**Hover as an id range.** Occurrences are numbered depth first, so a body's or part's faces have
consecutive ids, and hovering lights one range set by a uniform, with no buffer writes.

**Packed batches.** Every occurrence used to take at least one object threadgroup. Definitions
under 16 meshlets now share batches of 32 meshlets drawn from many occurrences.

**One residency set per segment.** Each segment's set is filled and committed once and never
written again, so it can be wired on a background thread. The previous single set was being wired
in the background while the engine thread added to it, which Metal's validation layer caught.

**Amended (0.17.1): one set per arrival, until it is resident.** A Metal queue takes 32 residency
sets at most, and a document keeps every segment it is given: an import writes one each time a
quarter of its time so far has passed, each refinement writes more, and files opened together each
bring theirs. A large file looked at for half a minute, or twenty files opened together, aborted in
`addResidencySet`. The segments that arrive in one sync now share a set, filled and committed once
and wired in the background as before. Once it is wired, its buffers join the renderer's shared
set, which no background thread wires, and it retires with the last frame that may read through
it. At most 8 arrivals wait to be wired; past that the oldest joins the shared set anyway, and the
next frame's commit wires what is left of it. `renderer_test.mm` draws 48 documents arriving at
once, and one at a time.

## Results

Generated assemblies of one 4 × 4 × 8 mm box (`Tools/make_big_assembly.py`):

| | 100k parts | 1M parts |
|---|---|---|
| File | 75 MB | 774 MB |
| Tokenize | 17–48 ms | 118–128 ms |
| Read structure | 30 ms | 184 ms (was 840 ms) |
| Frame rate while dragging | 119.8 fps | 118 fps (was 68 fps before packing) |
| Footprint while rendering | 580 MB | 1.3 GB (was 2.1 GB before packing) |
| Footprint once frames stop | 361 MB | 1.1 GB |

| Check | Target | Measured |
|---|---|---|
| Hide and undo a part of 1M faces | ≤1 ms | under 1 ms (unit test) |
| Search 1M names | within a frame | 2.1–2.7 ms, split across cores |
| 10M-triangle STL | display rate | 119.3 fps, 553 MB after interaction (760 MB at M1) |

## What is not understood

The million-part scene still holds about 1 GB of memory the system attributes to the process as
"owned physical footprint (unmapped)" once it renders continuously. It does not grow with time, does
not follow the payload size (halving it changed nothing), and grows with the number of draws
(4,096 batches per draw used the least). It appears to be driver memory for mesh shading that
scales with the threadgroups dispatched. Finding its cause needs Metal System Trace, and is left for
M8, along with a classic instanced path for definitions small enough not to need meshlets.

## Not measured

- Scrolling the tree by hand. The table is virtualized and rows are fixed height, so its cost does
  not depend on row count, but no frame times were taken.
- Real mouse and keyboard use of hold-H and hold-G. The engine paths are covered by unit and GPU
  tests, and the live app was driven only by the scripted exercise.

## Addendum (2026-11-16): parts opened by a face

**Hiding or ghosting a face of a closed part opens it: the part draws both sides.**
- A closed part culls its back faces, in the rasterizer and by its meshlets' normal cones. Hide one
  of its faces and its inside, seen through the gap, is all back faces: on a matryoshka's thin
  shell only the far half of the inner wall showed and the top cap vanished as the camera dropped
  below it; a sprocket with its top face hidden looked see-through from above and solid from
  below, and its edges floated with nothing drawn behind them.
- An occurrence whose word has `kStateFaceHidden` or `kStateFaceGhost` (`kStateOpened`), of a closed
  definition, is opened. It is drawn as an open surface is in every pass: no back-face culling,
  no cone test, and `kFlagOpen` on its vertices, so its back faces take the style's inside tone
  and a section through it has no cap; the caps draw closed parts only, so it also leaves their
  count. Nothing new is stored: the summary bits stay exact through set, clear, undo and redo.
- **Metal.** `SceneTables::syncOpened` keeps a small list of the opened parts' batches (`kind` or'd
  with `kBatchOpened`) and a bit per occurrence, rebuilt only when the set changes and drawn
  wherever the open batches are. The closed batches leave out a part whose word says opened and
  whose bit agrees. The state words are rewritten in place while a frame may be in flight, so the
  bit is read only for a part whose word says opened, and a part seen with a new word and the old
  bits draws as it was, once, rather than in neither list.
- **WebGPU.** The compute cull puts an opened part's meshlets in the odd (open) lists, with no
  cone test, and `planLists` sizes those lists by the same rule from the same words.
- **Cost** (offscreen, 1600 × 1000, GPU median): with nothing opened, as before (1M-part rack
  15.3 ms at 1× and 9.7 ms at 5×, against 15.8 and 10.2 before; 100k, 3.73 and 1.39 against 3.74
  and 1.39). With 1 or 1,000 parts opened, unchanged; with every one of the million opened,
  +8% at 1× and +13% at 5×. A state change rebuilding the list takes 2.4 ms at 1M occurrences
  (7.7 ms with all of them opened), against 1.2 ms before.
- Found on the way: Metal's draws found their batches through a table of multiples of 4,096, so a
  range starting elsewhere, as the open batches after the closed ones do, drew the closed batches
  again and never its own. A batch range now carries its buffers and binds them from its own
  first batch.
- **Where an opened part touches another, the part it touches shows.** Two parts that touch do
  so with opposite normals, so from any view one of the pair is a back face, and while every
  closed part culled them nothing fought. An opened part draws its back faces, and where they lie
  on another part's face the two take turns pixel by pixel as the view moves: on the matryoshka,
  where the upper's shell rests flat on the lower's lip, they differ only by rounding, and where
  its skirt wraps the lip, the two tessellations cross. The inside of an opened part (a vertex
  whose normal faces away from the eye) is drawn a hair behind where it is: by twice the chord
  error (`GpuDefinition.edgeLift`, which two parts' facets can cross by), and at least half a
  pixel at its depth for depth precision on flat contacts. The point slides along its own view
  ray, so it covers the same pixels, and section planes and the shadow use the true point. Every
  pass that draws surfaces moves it alike, so the shell's equal-depth blend still matches. A
  vertex cannot know its triangle's facing, but faces never share vertices, so a flat face's
  vertices agree exactly, and on a curved face the change falls at the fold, where its near and
  far sheets meet. The other way round, the inside drawn in front, would keep an opened part
  looking hollow at its contacts, but a wall thinner than the lift would then show its inside
  through its outside, and on a curved contact the dashes return once zoomed in past the lift.
- A wall tessellated more coarsely than it is thick could have shown its opened inside through its
  outside. The same sink keeps it behind, up to twice the chord error.
