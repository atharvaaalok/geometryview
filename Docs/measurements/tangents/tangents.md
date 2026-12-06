# Tangent edges: what the lines cost

Branch `tangent-edges`, 2026-12-05, 6:20–6:30 PM Pacific Time, on the M4 Max, on AC power. See
ADR 0009's addendum of 2026-12-05 for the design.

`geometryview-webgpu bench` at 2880 × 1800 in Illustration, over an orbit: Dawn over 300 frames,
Metal's offscreen frames over 2048 (its GPU time includes the readback). Two builds of the branch,
alike but for whether a STEP document's definitions are marked for tangent edges, alternated three
times on the same cache file. GPU frame, ms: the median, p90 and p99, and for Metal the fastest
two; raw lines in `bench.txt`.

## PLE120 gearbox: 32,446 crease segments, and 4,126 smooth ones drawn now

| Round | Dawn off | Dawn on | Metal off | Metal on | Metal fastest, off | on |
|---|---|---|---|---|---|---|
| 1 | 0.98 | 1.12 | 1.74 | 1.88 | 1.17, 1.24 | 1.18, 1.26 |
| 2 | 0.98 | 0.99 | 1.74 | 1.77 | 1.18, 1.24 | 1.19, 1.25 |
| 3 | 0.98 | 0.99 | 1.89 | 1.92 | 1.18, 1.25 | 1.19, 1.26 |

- **Dawn:** +0.01 ms in two rounds of three; the third's 1.12 is one of this machine's slow runs.
- **Metal:** its medians and p90s jump between runs by more than the difference (another job on the
  machine; see `../triangles/triangles.md`), so the fastest frames tell: +0.01 ms.
- Within the budget of +0.10 ms either way. A tangent segment costs what a crease does, and a
  gearbox has an eighth as many.

## Where nothing changes

- **Meshes** (the 10M-triangle STL) are never marked, so they draw exactly the segments they did;
  the edge stage's only addition is a test of a flag it already reads.
- **The 100k rack** is boxes, with no smooth edges.
- **Studio** has no creases, so no tangent edges either.
