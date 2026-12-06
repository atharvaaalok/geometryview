# A deep folder on a slow disk

How soon a folder opened deep in a large tree is listed, now that it is listed first
(ADR 0017, addendum of 2026-12-05). Measured on 2026-12-05, 6:45–7:00 PM PT, on an M4 Max, with
the debug build's `gcli`.

The tree: test-models (1,862 files) with `Tools/make_library_tree.py test-models/live-tree`
added, 12,000 small STL files in 1,200 families three folders deep: 13,862 files in 1,346
folders. The folder opened is `live-tree/a07/b03/c05`, 10 files, four folders down.
`GEOMETRYVIEW_SCAN_DELAY_MS` waits before each folder is read, standing in for a server's round
trip per folder.

```sh
gcli library <metallib> <helper> <cache> "$PWD/test-models" --scan-only --first live-tree/a07/b03/c05
GEOMETRYVIEW_SCAN_DELAY_MS=20 gcli library … --scan-only --first live-tree/a07/b03/c05
```

| per folder | folders named | its first file | it, whole | the whole tree |
|---|---|---|---|---|
| no wait | 0.000 s | 0.000 s | 0.000 s | 0.124 s |
| 20 ms | 0.120 s | 0.145 s | 0.145 s | 32.7 s |

- At 20 ms a folder, the folder opened is whole after 0.145 s: the five folders around it named
  (100 ms of waits) and itself read. Before, the gallery showed nothing until the whole tree was
  read, 32.7 s here, and then the root, not the folder.
- The walk alone, without writing the listing, on a warm local disk, five rounds each, the old
  `fts` walk and the new one in turn: `fts` 25.4–27.4 ms (41.5 ms cold), the new walk
  23.7–26.1 ms (29.3 ms cold), for 15,208 entries. Read one `stat` per file, the new walk took
  35–40 ms; reading each folder in bulk with `getattrlistbulk` made it as fast as `fts`.
- The app's settle check could not be run on this tree: the app reaches only connected folders,
  and connecting one changes its settings. `gcli` runs the same scan through the same C interface.
