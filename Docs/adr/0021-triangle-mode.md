# ADR 0021: Triangle mode, picking single triangles of a mesh

Status: accepted (2026-12-05).

## Context

An STL file is nothing but triangles. The viewer could show them (ADR 0019) but never name one:
clicks select faces, and a mesh file's faces are regions of many triangles grouped by angle
(ADR 0009). The user asked to hover over and select single triangles, and chose a fourth selection
mode, Triangle, shown only while a mesh file is open.

Two facts shaped the design:
- **The id buffer names faces, not triangles.** A per-pixel triangle id would cost every frame:
  `[[primitive_id]]` costs about 21% on Metal, and Safari's WebGPU has no `primitive_index`.
- **Nothing tied the cache to the file's triangle order.** Welding, region growing and
  meshoptimizer's meshlets reorder triangles, and dropping unreadable or collapsed facets shifts
  the numbers that remain.

## Decisions

**1. The mode.**
- `SelectionMode::Triangle` (`GeoSelectTriangles = 3`): the 4 key, a fourth segment of the toolbar's
  picker, and Edit › Select Triangles. These show only while a mesh document is open
  (`summary.selection.meshes`).
- Hover lights one triangle. A click selects it. Shift-click adds or takes away. Esc, or a click
  on nothing, clears. At most 65,536 are selected (`TriangleSelection::kMax`).
- Hide, Ghost and Isolate are off in this mode; Fit frames the selected triangles. Switching modes
  clears the other kind of selection. The mode falls back to Face when the last mesh file closes.

**2. Finding the triangle: a GPU ray test, asked only when it may have changed.**
- The hover probe reads the face id and depth under the pointer as before. On a mesh document, the
  core casts a ray through that point, in the definition's space and in double precision. It sends
  it to the renderer as a `TriangleQuery`, with the face and the definition's meshlet count.
- With the next frame, three dispatches, a thread per meshlet:
  - each meshlet's bounding sphere is tested against the line;
  - meshlets that meet it test their triangles of the picked face (Möller–Trumbore, both sides),
    keeping the nearest to the depth point;
  - the meshlet holding the winner writes the answer and the hovered mark.
- Positions decode as drawing decodes them. `triangles.metal` and `triangles.wgsl` are twins.
- **The answer comes back as ids do:** Metal through a ring of three CPU-visible buffers; WebGPU in
  the hover probe's own readback, so no new `mapAsync`. Meanwhile the GPU draws the hovered
  triangle from what it wrote itself, a frame before the core knows it.
- **No question when the answer is known:** if the line through the pointer's new point still
  meets the last triangle found, nothing is asked. A click waits for its answer, as held picks
  do.
- The winner is a triangle's index among its definition's triangles, as the meshlets store them.

**3. Drawing the marks.**
- A marks pass in the main pass, before the annotation marks, 21 vertices a triangle:
  - its fill, in the style's hover or selection tint;
  - its three sides in ink, at least 1.5 px wide.
- Marks are lifted toward the eye as edges are, depth-tested without writing depth, and clipped by
  the section. They write colour alone, so ids, outlines and AO are unchanged.
- **A selected triangle's sides fade with its size on screen:** from 6 side widths of altitude
  down to 2 (`smoothstep`). So many small selected triangles read as one tinted region, not a mesh
  of ink. The hovered triangle keeps its sides, to be found.
- With nothing hovered or selected, the pass isn't encoded.

**4. A triangle's number in its file: the `TriangleSources` section.**
- Each mesh definition's cache segment can hold `SectionKind::TriangleSources` (18): a `u32` per
  triangle, parallel to its triangles, holding the facet's 0-based place in the file, or
  `kNoTriangleSource`.
- **The number travels with the triangle through import:**
  - `stl_reader` keeps `TriangleSoup::numbers`, empty while they are the identity. A facet dropped
    as non-finite, or an ASCII facet without three readable corners, still uses up its number.
  - Welding carries the numbers past collapsed triangles.
  - The packer matches meshoptimizer's output back to the unit's triangles by corner ids
    (`TriangleMatcher`): each triangle is listed once, under its least corner, and a repeated
    triangle matches each copy in turn.
- **Kept off the GPU:** the section is written last in its segment. When it fills at least a page
  (4,096 triangles), it starts on a page of its own. `format::gpuBytes` and `Segment::gpuSize()`
  give the part a renderer is given:
  - Metal wraps only that much of the mapping;
  - WebGPU uploads only that much;
  - `CacheStream` places only that much and holds none of the section in memory.
- STEP definitions have no section; a cache made before it has none either. Their numbers are
  unknown.

**5. Reading numbers and corners when wanted, through one host call.**
- `Host::readBytes(read, path, source, offset, length)` reads a few bytes of an open file
  (`source`) or of its cache file, answering in `Core::bytesRead`, never within the call.
- **Only two triangles are described:** the hovered one, and the last one selected.
  - **Number:** on the Mac, the cache file is mapped and the number is read in place. On the page,
    segments are streamed, so the core reads 4 bytes at `Segment::fileOffset()` plus the section's
    offset: a `Blob.slice` of the kept cache file, or a range request for a URL.
  - **Corners:** for the last selected triangle with a known number, 36 bytes at
    `84 + 50 × number + 12` of the file. They count as the file's own only if each lies within one
    grid step (`decodeScale`) of a drawn corner. An ASCII file, a file changed since, or a failed
    read shows the corners as drawn, marked "≈".
- **One read of each kind at a time.** A sweeping pointer waits for one answer before asking for
  the next, and each triangle is asked about once.
- **Where the page reads the file from:** it keeps the file each STL was imported from, if the file
  is on disk, or else the URL that served it. It never holds the bytes in memory for this. The
  launcher's `/file/` and its static files now answer single range requests (206).

**6. The interfaces.**
- **C API:**
  - `GeoTriangleInfo`: document, body row, number, exact, corners in the file's order, a unit
    normal from the corners (an STL file's own normals aren't trusted), and area;
  - `geo_engine_triangle(index or GEO_HOVERED_TRIANGLE)`;
  - `GeoEventTrianglesChanged`, sent when the selection or the hovered triangle changes, and when
    a number or the file's corners arrive.
- **Cards:** one triangle shows "Triangle 12,345" (1-based), its corners, normal, sides and area.
  Several show the count and total area. Both have Fit, Copy (tab-separated, a row a triangle)
  and Clear. The hover chip names the triangle.
- **Protocol** (`geometryview.api/1`): `hover` and `selection` events carry `triangle` in triangle
  mode.
  - **Unlike the plan, `pick` answers don't name the triangle.** They answer from the frame at
    once, and finding the triangle takes the GPU a frame. The events that follow do name it.
  - A triangle's number and exact corners can come in a later event than the triangle itself.

**7. Cache revision.** STL caches are keyed by `kMeshImportRevision = 2` (ADR 0011):
- revision 1 was the noise islands (ADR 0009);
- revision 2 adds the numbers.

Neither was released on its own. Moving to 2 keeps development caches made at 1, which have no
numbers, from being used. STEP caches are unchanged.

## Consequences

- **Costs** (`Docs/measurements/triangle-select/`):
  - Unused, the mode costs nothing.
  - On the 10M-triangle STL, a query in every frame adds 0.01–0.02 ms on Dawn, and nothing that can
    be told apart on Metal. Hovering allocates nothing per frame.
  - Importing the numbers adds about 6% to that file's import (1.140 → 1.209 s median), 6 B a
    triangle at peak and 4 B a triangle of cache.
- **Tests:**
  - numbering through the reader, welding and the packer, with drops and duplicates
    (`stl_reader_test`, `triangle_sources_test`);
  - the section kept off the GPU, and where a streamed segment's numbers lie in its file;
  - core tests for the ray questions, clicks, numbers, exact and inexact corners, and reads that
    end after their triangle is gone;
  - Metal and WebGPU ray tests on a wavy sheet; goldens `triangle-{hover,selected,section,small}`;
  - the page's end-to-end test, checking the number and the file's corners through the launcher;
  - the app's `--chrome-check`, which names the triangle it selects.
- **Not done:** exact corners for ASCII STL files, which would need byte anchors in the cache, and
  triangle picking on STEP models, whose triangles are the viewer's own.
