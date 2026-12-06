# Triangle mode: what it costs

Branch `triangle-select`, 2026-12-05, 10:15–10:40 PM Pacific Time, on the M4 Max, on AC power.
Another workload kept the load average between 40 and 86 throughout, so each comparison alternates
its two sides under the same load. See ADR 0021 for the design.

## GPU time with a query in every frame

`geometryview-webgpu bench test-models/cache/stl10m.geoblob --size 2880 1800`, an orbit of the
10M-triangle STL, alternating plain runs with `--triangle-query`. That flag asks a triangle query
in every frame, along the view through the model's middle, and draws the hovered triangle. A
pointer moving onto a new triangle in every frame costs at most this much. Raw numbers are in
`bench.txt`.

| Renderer | Plain, p50 / p90 | With a query each frame | Fastest frames, plain / query |
|---|---|---|---|
| Dawn (WebGPU) | 3.52–3.53 / 3.57–3.58 ms | 3.54 / 3.58–3.59 ms | |
| Metal | 3.23–6.74 / 6.05–9.59 ms | 3.26–6.73 / 6.88–9.68 ms | 2.99–3.03 / 2.98–3.04 ms |

- **Dawn:** the query adds 0.01–0.02 ms at p50, against a budget of 0.2 ms.
- **Metal:** its spread under this load hides any difference at p50. Its fastest frames match
  within 0.03 ms, against a budget of 0.1 ms.

A query tests only the meshlets of the face drawn under the pointer, first against their spheres,
which is why it costs so little on a 10M-triangle face.

The first Dawn runs put the query before the culling pass, outside the timed passes, so they
measured nothing. In the branch the query follows the cull, inside the frame's timing, and the
numbers above are from there (`dawn2` in `bench.txt`).

## In the app

`GeometryView --exercise --hover-triangles` on `stl10m.stl`. It turns on triangle mode and rounds
the view's middle with the pointer, unpressed, at 500 points a second for 6 s. That finds a triangle
in nearly every frame.

| Run | Allocations by our code in the last frame |
|---|---|
| Drag (`--exercise`) | 0 |
| Triangle hover (`--exercise --hover-triangles`) | 0 |
| Either, with `GEOMETRYVIEW_TRACE=1` | 1, the trace's own completion block |

`GEOMETRYVIEW_ALLOCS=stacks` shows the frame's other allocations, 57 of them, all inside Metal and
Core Animation. They include the compute encoder Metal makes for the query.

Unused, triangle mode costs nothing:
- No query is asked outside the mode or off a mesh.
- With nothing hovered or selected, the marks pass is not encoded.
- The WebGPU answer rides on the hover probe's existing readback.

## The marks, by size

A selected triangle's sides fade as its smallest height on screen falls from 6 side widths to 2.
Many small selected triangles then read as one tinted region rather than a mesh of ink; up close,
each keeps its outline. The hovered triangle keeps its sides at every size. Goldens:
`Tests/golden/triangle-{hover,selected,section,small}.png`.

## Numbers in the file: what importing them costs

`gcli import test-models/large/stl10m.stl`, release, 2026-12-05 at 10:49 PM Pacific Time. Five
runs alternated with numbering switched off by a temporary switch, removed afterwards. The load
average was 7 to 22.

| | Without numbers | With numbers |
|---|---|---|
| Total, runs 1–5 | 1.135, 1.140, 1.152, 1.100, 1.193 s | 1.190, 1.250, 1.209, 1.217, 1.204 s |
| Pack stage | 0.509–0.531 s | 0.546–0.601 s |
| Peak memory | 2.559 GB | 2.622 GB (+62 MB, 6 B a triangle) |
| Cache file | 120.2 MB | 160.3 MB (+40 MB, 4 B a triangle) |

- **Time:** the median rises from 1.140 to 1.209 s (+6%). The rest of the cost is in matching
  meshoptimizer's triangles back to the file's and in writing the section.
- **Within the gate:** every run is within `perf_gate.py`'s 1.225 s + 5% (1.286 s).
- **Memory:** the first matcher listed each triangle under all three of its corners, which cost
  +104 MB at peak. Listing each triangle once, under its least corner, halved that.
- **Not on the GPU:** the numbers come last in the segment, so a renderer is given none of them.
  On their own pages, they're not even mapped into the GPU's buffer.

## Reading a triangle's number and corners

Nothing is read until a triangle is hovered or selected, and only for the hovered triangle and the
last one selected.

**On the Mac:**
- Numbers are in the mapped cache file, so a hovered triangle's number costs a memory load.
- A selected triangle's corners are one 36-byte `pread` of the STL file, off the engine thread.

**On the page:**
- A number is a 4-byte read of the cache file the page kept: a `Blob.slice`, or a range request
  for a URL.
- The corners are a 36-byte slice of the STL file, or a range request, as the launcher's `/file/`
  now serves.
- One read of each kind runs at a time, so a pointer sweeping across thousands of triangles waits
  for one answer before asking again.

`Launcher/test/page.test.mjs` checks both reads on a sheet STL opened through the launcher. On
stl2m.stl in the app, `--chrome-check` hovered a triangle in 51 ms, selected it, and showed its
number with the file's own corners.
