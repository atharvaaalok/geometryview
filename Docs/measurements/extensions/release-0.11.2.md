# Before 0.11.2: what X1 to X10 cost with nothing enabled

ADR 0023, decision 9, asks that extensions cost nothing while none is enabled. 0.11.0 brought X1
to X10 together, each argued free from its code; this times the whole of them once. Measured on the
M4 Max (12 performance cores, 4 efficiency cores, 64 GB), 2026-12-07, afternoon, Pacific Time.

## Frame time

As for 0.8.0 (`release-0.8.md`): `geometryview-webgpu bench` at 2880 × 1800 in Illustration over an
orbit, 0.10.1 (`76e8974`, built from its tag) against this branch (`ee9e1bc`), the same cache
files. Four rounds, which build goes first swapped each round; Metal's offscreen frames over 2048,
Dawn's over 300. Median GPU frame, ms, the median of the four. Raw lines in
`release-0.11.2-frames.txt`.

| Fixture | Triangles | Metal: 0.10.1 | 0.11.2 | Dawn: 0.10.1 | 0.11.2 |
|---|---|---|---|---|---|
| PLE120 gearbox | 107k | 5.06 | 5.07 | 1.15 | 1.15 |
| Rack, 100k parts | 1.2M | 6.81 | 6.72 | 3.80 | 3.79 |
| 10M-triangle STL | 10.0M | 6.21 | 6.40 | 3.52 | 3.62 |

- **PLE120 and the rack:** the same, within the runs' spread. Metal on PLE120 ran at its 5.0 ms
  mode throughout, in both builds, as 0.8.0 saw now and then.
- **The 10M STL on Dawn is 0.10 ms slower (2.8%), every round** (3.52–3.53 against 3.61–3.62). On
  Metal the rounds overlap (6.07–6.41 against 6.28–6.43). Bisected on Dawn, it came with X2's
  `dd98464`, drawn meshes coloured by fields: every vertex now carries a field value to the
  fragment, -1 for none, and the fragment asks whether it has one. 0.11.1 is the same 3.62.
  Carrying the value in the point's spare fourth component instead, one varying fewer, was slower
  (3.73), and was not kept. Removing it altogether needs a pipeline without fields, a variant of
  every surface pipeline; for 0.1 ms at 10M triangles, under 1% of a 60 Hz frame, it is left as
  it is.

## The page's engine

| | 0.10.1 | 0.11.2 | |
|---|---|---|---|
| `geometryview-web.wasm` | 1,214,971 B | 1,410,980 B | +16.1% |
| gzipped (`gzip -9`) | 489,755 B | 573,583 B | +17.1% |
| `geometryview-thumbs-web.wasm` | 630,346 B | 727,526 B | +15.4% |

The drawings, appearances, fields and legends, hooks, toolbar buttons, the geometry queries and the
kit's split: about 1.6% a milestone, against the 3% each of E1 to E7 was held to.

## The label layout

ADR 0023, decision 6, keeps the kit native partly because the label layout runs as the view moves,
"7.4 ms at 50,000 pins". Measured as it says, a layout a frame as the view turns a degree a frame,
with the history a live view keeps, in release (`labels_test.cpp`, run with `--no-skip`):

| Pins | Median | 90th percentile | Most |
|---|---|---|---|
| 5,000 | 0.65 ms | 0.71 ms | 0.91 ms |
| 50,000 | 7.44–7.55 ms | 7.81–8.01 ms | 8.44–8.85 ms |

## Found by these checks, and fixed

- **The rack's and the 10M STL's fixture caches had gone stale:** both builds read them as empty,
  the format having moved on since they were made. They were imported again for this run; the
  fixtures in `build/` are left to whoever next rebuilds them.
- **A drawing's see-through mesh caught clicks** after this release's fade fix (`d783d37`), which
  gave it the fade's state bit; the page's test found it once the WebAssembly engine was rebuilt.
  It is a ghost again (`b163945`).
