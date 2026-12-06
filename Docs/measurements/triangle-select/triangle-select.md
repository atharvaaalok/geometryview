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
