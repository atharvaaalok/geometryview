# Noise islands: what joining them changes

Branch `mesh-islands`, 2026-12-05, 7:00–7:25 PM Pacific Time, on the M4 Max, on AC power, with
another workload using about ten of its cores throughout. See ADR 0009's addendum of 2026-12-05
for the rule. Timings alternate a build of `main` and the branch, so both ran under the same load.

## Lines

Crease segments, the faces picked, and how many groups joined the surface around them.

| File | Triangles | Before | After | Faces before | after | Groups joined |
|---|---|---|---|---|---|---|
| A scanned airway (private) | 3,542,820 | 66,754 | 187 | 1 | 1 | 19,996 |
| `test-models/large/stl10m.stl` | 10,000,006 | 1,121,160 | 3,713 | 1 | 1 | 412,668 |

OCCT's sample STLs (`ThirdParty/.occt/src/data/stl`), CAD tessellations, crease/smooth/boundary
segments and faces:

| File | Triangles | Before | After | Joined |
|---|---|---|---|---|
| bearing | 24,680 | 112/0/134, 40 faces | 0/0/134, 2 | 38 |
| propeller | 7,374 | 114/0/0, 19 | 82/0/0, 7 | 12 |
| TR12J_OCC | 26,966 | 3342/0/0, 413 | 3326/0/0, 410 | 3 |
| TR12J_OCC64K | 67,498 | 4585/0/6, 119 | 4577/0/6, 119 | 3 |
| head | 117,694 | 2617/0/10797, 107 | 2606/0/10797, 107 | 4 |
| motor, sh1, sh2, shape, video_part | | unchanged | unchanged | 0 |

Drawn in Technical side by side: `bearing`'s 112 creases were dashes beside a boss, off any
feature, and every outline stays; `propeller`'s 32 were slivers' borders, and its blades and hub
draw as before.

## Import

`gcli import`, seven runs each, alternated; total seconds, fastest and median.

| File | main | branch |
|---|---|---|
| stl10m | 1.444, 1.889 | 1.439, 2.129 |
| airway | 0.432, 0.451 | 0.418, 0.453 |

The fastest runs tie; the medians move with the other workload, by as much either way. The pass
itself, traced over three runs: 2.6–2.9 ms on the airway (budget 10 ms), 19.9–21.8 ms on stl10m
(budget 30 ms), in three parts: the sides of small groups' triangles (`uses` from the edge
matching, counted inside its partitions, a byte per edge), the sides across to the groups around
them, and the join.

**Memory**, stl10m: the trace's peak 2,013 → 1,967 MB; the process's maximum resident set 2,626 →
2,556 MB. Fewer faces' borders split fewer vertices.

**Cache file**, stl10m: 158,138,368 → 120,242,176 bytes (−24%), for the same reason.

## Drawing

`geometryview-webgpu bench` at 2880 × 1800 in Illustration, over an orbit: Dawn over 300 frames,
Metal's offscreen frames over 2048. The same STL imported before (`test-models/cache/
stl10m-islands.geoblob`, kept as the edge pass's stress case) and after (`stl10m.geoblob`), three
alternating rounds. GPU frame, ms: median, p90, p99, and Metal's fastest two; raw lines in
`bench.txt`.

| Round | Dawn before | Dawn after | Metal before | Metal after | Metal fastest, before | after |
|---|---|---|---|---|---|---|
| 1 | 5.43 | 3.53 | 8.02 | 6.47 | 6.62, 7.10 | 3.01, 4.93 |
| 2 | 5.43 | 3.53 | 8.05 | 6.32 | 6.72, 7.11 | 3.00, 4.93 |
| 3 | 5.41 | 3.53 | 7.97 | 6.29 | 6.71, 7.12 | 3.01, 4.85 |

A million segments fewer to expand and ink: Dawn's frame is 35% shorter, Metal's fastest less than
half.

## Where nothing changes

- **STEP files** are never meshed from triangles, so they never pass through this code, and their
  cache keys are as they were: no STEP file is imported again.
- **STL files are imported again, once**: their keys carry the mesh import's revision, 1.
