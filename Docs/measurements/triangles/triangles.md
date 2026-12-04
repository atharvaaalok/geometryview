# Showing the triangles: what the lines cost

Branch `triangles`, 2026-12-04, 10:45–11:00 AM Pacific Time, on the M4 Max, on AC power. See
ADR 0019 for the design.

`geometryview-webgpu bench` at 2880×1800 in Illustration, over an orbit: Metal's offscreen frames
over 2048 frames (its GPU time includes the readback), Dawn's over 300. Median GPU frame, ms, two
alternating runs; raw lines in `bench.txt` and `bench-off.txt`.

## Lines on against off

| Fixture | Triangles | Metal off | Metal on | Dawn off | Dawn on | Dawn lists |
|---|---|---|---|---|---|---|
| 13S4P pack | 332k | 2.20–6.04 | 5.86–5.87 | 1.21–1.22 | 1.27–1.28 | 5.6 → 9.4 MB |
| PLE120 gearbox | 107k | 4.99–5.01 | 5.04 | 0.98–1.00 | 1.03–1.15 | 3.0 → 4.2 MB |
| 10M-triangle STL | 10.0M | 7.75–7.85 | 8.05–8.07 | 5.27–5.39 | 6.45–6.52 | 269 → 384 MB |

- **Metal:** within the noise on the CAD models, and +0.25 ms (3%) on the 10M-triangle STL: the
  barycentric input and a few instructions per pixel.
- **Dawn:** +0.05 to +0.15 ms on the CAD models, and +1.1 ms (21%) on the 10M-triangle STL, from
  the wide lists (no vertex reuse past the corner bits) and the corner varying. The lists take
  half as much memory again on the STL (+115 MB), only while the lines are shown.
- The pack's Metal frame is bimodal on this machine today (2.2 or about 6 ms, at HEAD as well);
  its on-off difference is lost in that.

## Lines off: the everyday path is unchanged

HEAD (`c3e7b11`) built beside the branch, the same blobs, alternating:

| Fixture | Metal: HEAD | branch | Dawn: HEAD | branch |
|---|---|---|---|---|
| 13S4P pack | 5.48–6.47 | 6.42–6.44 | 1.21 | 1.22–1.40 |
| 10M-triangle STL | 7.59–7.69 | 7.64–7.66 | 5.25 | 5.24–5.27 |

The same within the noise, as expected: Metal's lines-off pipelines compile the line code out
(function constant 10), and WebGPU's keep their narrow lists.

The Metal offscreen numbers are higher than P8's (1.78 ms for the pack in Metal style), at HEAD as
well: another job held a core at 100% throughout and Chrome's GPU process was active. The Dawn
numbers match P8's (1.57 ms for the pack in Metal style, against 1.55).
