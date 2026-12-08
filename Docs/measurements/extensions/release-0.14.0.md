# Before 0.14.0: what 0.12 to 0.14 cost with nothing enabled

ADR 0023, decision 9, asks that extensions cost nothing while none is enabled. 0.12.0 and 0.13.0
went out without being timed this way. This note times them, with 0.14.0's additions, against
0.11.2, the last release timed (`release-0.11.2.md`). Measured on the M4 Max (12 performance cores,
4 efficiency cores, 64 GB), 2026-12-08, early morning, Pacific Time.

## Frame time

The method is 0.11.2's:
- **The tool:** `geometryview-webgpu bench` at 2880 × 1800 in Illustration over an orbit.
- **The builds:** 0.11.2 (`5dd3a94`, built from its tag) against this branch (`2ea1ce6`), reading
  the same cache files.
- **The runs:** four rounds, swapping which build goes first each round. Metal times 2048
  offscreen frames, Dawn 300.
- **The figure:** the median GPU frame in ms, then the median of the four rounds. Raw lines are in
  `release-0.14.0-frames.txt`.

| Fixture | Triangles | Metal: 0.11.2 | 0.14.0 | Dawn: 0.11.2 | 0.14.0 |
|---|---|---|---|---|---|
| PLE120 gearbox | 107k | 1.44 | 1.44 | 0.99 | 0.99 |
| Rack, 100k parts | 1.2M | 4.62 | 4.59 | 3.80 | 3.80 |
| 10M-triangle STL | 10.0M | 3.30 | 3.29 | 3.64 | 3.64 |

Every fixture is within 0.5%, on both renderers. Metal on PLE120 ran at 1.44 ms in this session,
where 0.11.2's measurement found its 5.0 ms mode. Both builds are equally affected, so the
comparison holds.

## Found by these checks, and fixed

The branch as first timed was slower. Bisected across 0.12.0, 0.13.1 and the commits between, the
cost came from two 0.13 commits, both doing work on frames that use neither feature:

| | Dawn PLE120 | Dawn 10M STL | Metal 10M STL |
|---|---|---|---|
| 0.12.0 | 0.99 | 3.64 | 3.30 |
| `5c60ee1`, phantoms | 1.23 | 3.89 | 3.36 |
| `6c265ed`, lit in a colour | 1.28 | 3.92 | 3.48 |
| This branch before the fix | 1.23 | 3.92 | 3.47 |

`6c265ed`'s PLE120 rounds were noisy (1.23–1.38).

- **Phantoms (`5c60ee1`):** a drawn mesh with `outline: false` gives its bodies the quiet tag. To
  draw the line at such a body's border only where the other body is nearer, the composite pass
  read two depths inside its outline search, at every border of every frame. On Dawn, through
  Tint's Metal, that cost 0.24 ms a frame whatever the model. A build with those reads removed ran
  at 1.05 ms. The composite pipelines now come in a quiet variant (`kQuiet`, beside `kOutlines`),
  chosen only while some drawn mesh with no outline shows.
- **Lit in a colour (`6c265ed`):** every vertex carried a flat RGBA colour to its fragments, for
  the parts an extension lights in a colour of its own. That cost 0.11 ms on Metal at 10M
  triangles; a build without it ran at 3.30–3.33 ms. A lit part now carries its colour's index
  in the field value it has none of, as -1 less the index, so there is nothing extra per vertex.
  A drawing's field is a drawing's mesh's alone, and no appearance lights one; if one ever did,
  its field would win and its light would take the style's colour.

Both fixes are `2ea1ce6`. The goldens that draw phantoms and lit colours are unchanged on Metal
and Dawn. With the colour's index dropped on purpose, the appearances goldens fail, so they would
catch a lost colour.

## The page's engine

| | 0.11.2 | 0.12.0 | 0.13.0 | 0.14.0 | 0.11.2 to 0.14.0 |
|---|---|---|---|---|---|
| `geometryview-web.wasm` | 1,410,980 B | 1,410,977 B | 1,457,306 B | 1,467,021 B | +4.0% |
| gzipped (`gzip -9`) | 573,583 B | 573,583 B | 592,130 B | 596,433 B | +4.0% |
| `geometryview-thumbs-web.wasm` | 727,526 B | 727,526 B | 775,264 B | 783,562 B | +7.7% |

- **0.12** added nothing to the engine: it is the launcher's and the viewers'.
- **0.13** added 3.3% to the engine for five capabilities: phantoms, dimensions, scoped hooks, the
  kit's last calls, and pointer and key events.
- **0.14** added 0.7%.
- **The STEP importers** are unchanged: 513,880 B, and 557,510 B threaded.

## The page's mesh packing

0.14.0 packs drawn meshes in a worker kept for them, and keeps the last eight packs (`e04e021`).
Measured in Chrome over WebGPU, from the engine's request to the packed blob, through the page's
own call:
- **The old way:** a fresh worker each request, nothing kept, timed in the same page with a
  temporary switch.
- **The requests:** a grid of 400 × 400 points (318,402 triangles, about 10 MB of request, as in
  `e3.2.md`); a second grid like it; and the box `page.test.mjs` draws. Each request differs from
  the one before it.
- **The runs:** three rounds; ms.

| Request | Old way | 0.14.0 |
|---|---|---|
| The first grid, worker started | 192–216 | 191–193 |
| The second grid, worker warm | 191–204 | 186–188 |
| The first grid again | 188–192 | 2.2–2.4 (kept) |
| The box, worker warm | 7.7–7.9 | 2.9–3.5 |
| The second grid again | 189–198 | 2.3–2.4 (kept) |

- **Starting a worker** costs about 5 ms, the box's difference. Against a large pack it is lost
  in the runs' spread.
- **A request seen among the last eight** comes back in about 2 ms instead of 190. That covers
  hashing it (SHA-256 of 10 MB) and handing the kept blob back: a focus stepped back to, or a
  drawing set again as it was.
