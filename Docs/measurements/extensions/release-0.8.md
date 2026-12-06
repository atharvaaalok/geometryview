# Before 0.8.0: the plan's gates, for the whole release

Measured on the M4 Max (12 performance cores, 4 efficiency cores, 64 GB) and an iPhone 16 Pro,
2026-12-05, afternoon, Pacific Time. E1 to E7 go out together as 0.8.0.

## Nothing loaded costs nothing: frame time

E5, E6 and E7 were each argued free when nothing is loaded, from their code and the page engine's
size, rather than timed. So the whole release was timed once: `geometryview-webgpu bench` at
2880 × 1800 in Illustration over an orbit, the build from before E2 (`595a231`, cache format 6
already) against `main` (`e7f32f5`), the same cache files. Four rounds, which build goes first
swapped each round; Metal's offscreen frames over 2048, Dawn's over 300. Median GPU frame, ms, the
median of the four. Raw lines in `release-0.8-frames.txt`.

| Fixture | Triangles | Metal: before | 0.8.0 | Dawn: before | 0.8.0 |
|---|---|---|---|---|---|
| PLE120 gearbox | 107k | 1.98 | 1.98 | 0.98 | 1.02 |
| Rack, 100k parts | 1.2M | 4.92 | 4.56 | 3.81 | 3.81 |
| 10M-triangle STL | 10.0M | 7.59 | 7.67 | 5.31 | 5.32 |

The same, within the runs' spread. PLE120 runs at 0.97–0.98 ms on Dawn or about 1.28, in both
builds, as E2 found; Metal on PLE120 now and then runs at 5.0 ms, in both. The rack's Metal median
before is raised by one round at 6.53.

Idle wakeups and memory with nothing loaded were measured through E4 (`--exercise`), and are argued
for E5 to E7: with no program, the app makes no XPC connection, so its network service doesn't run,
and nothing is read, laid out or published.

## Labels on an iPhone

The plan ranked label cost in WebAssembly on the iPhone its first risk; E4 timed layout in Node
alone. `test=labels` in the viewer, run in the iPhone shell (0.8.0, build 11) on PLE120: a drag
across the view, a step a frame, 360 frames, with no layer and with N labelled pins scattered
through the model's box, as E4.2 timed them natively. Frame intervals as `requestAnimationFrame`
saw them, ms; late is over 20 ms. iPhone 16 Pro, WKWebView at 60 Hz, a 804 × 1748 canvas; the phone
thermally nominal.

| Pins | Median | p90 | p99 | Longest | Late | GPU frame |
|---|---|---|---|---|---|---|
| None | 16.68 | 16.78 | 16.92 | 21.4 | 1 | 2.64 |
| 500 | 16.66 | 16.78 | 16.92 | 17.0 | 0 | 2.13 |
| 500, again | 16.66 | 16.78 | 16.88 | 18.0 | 0 | 2.07 |
| 5,000, crowding | 16.66 | 16.84 | 17.34 | 18.4 | 0 | 1.72 |

Every frame of the turn came on time with 5,000 pins. In Chrome on the Mac the same test, 500 pins:
16.67 ms throughout, GPU 1.74 ms with none and 1.79 with them.

## Found by these checks, and fixed

- **A program opening a model in the Mac app from /tmp or /var waited 10 minutes, then failed.**
  The launcher names a file by its real path, `/private/tmp/…`; the app's own paths for it, resolved,
  drop `/private`, and the two were compared as given. Both are now put in one form
  (`Programs.samePath`). The app's end-to-end test opens its model from the temporary folder, whose
  real path starts `/private/var`; it had opened it from the repository.
- **The review pins example asked for P, which is GeometryView's (orthographic or perspective):**
  the key was refused, and the command had none. It is N now, and Shift+N to undo. The examples'
  test granted every key; its page now refuses GeometryView's own, read from the page's key map.
- Before these: `fuzz_programs` and the version drawn past the Programs view's edge, ADR 0012's
  network service, the README (`Docs/measurements/extensions/e6.md`, and the commit before this).

## By hand

- **The Mac app,** 0.8.0 from this build, with the turbofan and the two examples connected: the
  programs row in the title area and the Programs view, looked at by the user.
- **The iPhone,** the 500-pin layer on PLE120, looked at by the user.
