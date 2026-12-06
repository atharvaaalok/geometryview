# ADR 0017: The gallery's foundation: pictures, the library service and its caches

Status: accepted (2026-11-11). G0 and G1 of the gallery plan.

## Context

The gallery shows whole folders of STEP and STL files: thousands of files, each a picture and a
few facts. The viewer was built to open one file at a time.
- An import ran the whole helper at full width, one file after another.
- A picture was a whole renderer set up and torn down, about 12 ms of overhead on the Mac.
- The import cache was the only cache, keyed for files opened, and evicted as one pool.
- In the browser, imports ran one after another on the page, and what was kept was named by bare
  file names, so two `part.step` files in two folders overwrote each other's cache file.

The gallery needs these to scale to a folder, without slowing down the file a person opens.

## Decisions

**1. Pictures are the engine's own, drawn by a kept renderer, on a clear sheet.**
- The thumbnailer (`geo_thumbnailer_*`) keeps one renderer for many files: 2.5 ms a picture
  at 256 px on the M4 Max, against 12 ms with a fresh renderer each time.
- A picture comes out premultiplied, with the part, its lines and its cast shadow. The sheet is
  drawn by the gallery from `geo_style_sheet`, so a row of pictures shares one sheet. Metal
  composites with two sources, which leaves every opaque frame as it was: the 20 goldens did
  not change. WebGPU carries alpha the same way.
- Lines are drawn for the picture's size (`line_scale`, clamp(cell / 320, 0.5, 1)), not scaled
  down from a large render. A one-part file takes its folder's colour (`first_color`).
- Each picture reports the part's box, from its pick ids, apart from its shadow. Parts stand on
  a row's baseline by it.

**2. Facts outlive cache files.**
- `scene::Facts` holds a file's box in millimetres, its triangles and faces as drawn, its parts,
  bodies and distinct bodies, the name inside it and its source hash.
- It is measured from a cache file: exactly from vertices where a placement rotates, from
  placed boxes where it only swaps axes.
- From a STEP file's structure alone (the helper's `--structure`), the box is estimated. A
  gallery lays a file out by it while the file waits to import.
- Facts, pictures and failures are kept as small files, so a folder seen before shows at once
  and imports nothing. Only a new style imports again, for files whose cache files were
  evicted.

**3. One library service per gallery, one gate per process.**
- `library::Service` takes the files a gallery wants, in bands: open, visible, near, prefetch. It
  gives each what it still needs: a look-up of facts and picture, then a structure pass, then an
  import, then a picture. Decisions are made on one thread; jobs run on threads of their own.
- `library::Queue` is the order, as pure policy. A job no longer wanted is dropped before it
  starts. Once started it runs on, since its result is kept, unless a job in view needs its
  slot. Only a file being opened or one in view cancels a running job.
- `library::ImportGate` counts OCCT workers. A gallery's imports together hold at most the
  performance cores. A file the person opens takes an open ticket, granted at once; while it is
  held, no gallery import starts, and those near the view or prefetched are cancelled.
- An advisory lock makes a second process wait for the first's import rather than repeat it. A
  second service on the same cache starts no helper. (It was on the source; since 2026-12-05 it is
  a file in the cache, `<key>.geoblob.lock`, which a network volume can't refuse to lock. See the
  addendum on network volumes.)
- Memory pressure runs one import at a time on a warning. On a critical warning it cancels
  imports and starts none.

**4. Imports run S at once with W workers each, chosen by measurement.**
- Gallery imports default to max(2, P / 2) at once with 2 workers each: on the M4 Max, 6 × 2,
  the 12 performance cores.
- See `Docs/measurements/gallery/g1-foundation.md`: on 496 CADBench files, 6 × 2 imports 3.9×
  faster than one import of 12 workers, with a peak under 3 GB. Throughput follows imports at
  once, since most files have too few slices for many workers; two each keep a large file from
  taking one worker's time.
- A file opened still gets one per performance core.

**5. The gallery's caches sit beside the import cache, each with its own budget.**
- `<cache>/gallery/facts/<K>.json` holds a file's facts, or why it failed.
- `<cache>/gallery/thumbs/<K>.<T>.png` holds a picture. Its note, `.json`, is written last and
  marks it whole.
- `<cache>/gallery/roots/<R>.json` holds a folder's last listing.
- K is the import cache's key, so an edited file is a new entry. T hashes the drawing spec and
  the engine's version.
- Eviction counts any suffix, and groups a key's files: a cache file with its refinements, or a
  file's pictures with their notes.
- Cache files the gallery imports are dated a year back, so they are evicted before any file
  the person opened.
- Prefetching stops while cache files fill 70% of their budget. Eviction runs at most every
  30 s and spares files open or in view.
- Pictures get min(free space / 100, 2 GB).
- Partial files older than two hours are swept at start.

**6. Folders are scanned natively and bounded.**
- `library::scan` walks with fts(3): no links, no hidden files, depth 32, 20,000 files, in
  batches of 256 or every 50 ms.
- Each folder follows what is under it, with its count. The listing is kept.
- The iPhone shell serves the same walk as NDJSON at `/scan/<id>/<path>?depth&limit`. It marks
  files that live only in iCloud, which are imported only when in view and confirmed.

**7. In the browser, the same policy, and storage keyed by where a file came from.**
- `import-queue.js` is `library::Queue` in JavaScript. Both run `Tests/data/gallery-queue.json`.
- `importers.js` runs a live lane, files opened one at a time, and a gallery lane. A file being
  opened cancels a refinement running.
- On a desktop the gallery has an importer of its own, which starts nothing while a file opens.
  On a phone one importer is shared, the gallery's job makes way, and nothing is prefetched.
- The import worker takes `cancel` and `structure`.
- OPFS v2 (`kept.js`, `library2/{blobs,notes,thumbs,sources}`) names entries by the first 128
  bits of SHA-256 over source, path, size, time and cache version. The note is written last.
- A file in a connected folder keeps no source copy: it is read from its folder again to refine.
- Eviction is least recently used, to a share of the browser's quota. Storage is asked to
  persist once a folder is connected. The first `library/` store is still read.
- Pictures are drawn in a worker of their own (`thumbs-worker.js`, `geometryview-thumbs-web`),
  with its own GPU device. It is replaced once its heap passes 256 MB.

## Consequences

- A folder of thousands of files can be shown without blocking the viewer. A file opened during
  a gallery's work starts at once.
- Pictures, facts and listings are new cache formats with versions of their own: Facts has
  `kVersion`, and picture keys hash the engine's version.
- A folder renamed imports again, since keys hash paths. An identity by inode is left for later.
- The browser's pictures arrive about 1.7 s after the worker starts, while its device and
  pipelines are built. After that each takes 4.5 ms.
- No GPU runs in CI. Every pure policy is tested there: the queue's cases, keys, eviction choices
  and the importers' lanes, by `node --test`. Metal and Dawn checks run on this Mac.

## Amendments

- **ADR 0006** (the helper): its options are flags in any order, `--level --definitions
  --workers N --structure`. The helper's descriptors are moved above 10 before they are placed,
  since a cache file at descriptor 3 was overwritten by the source.
- **ADR 0009** (composite): dual-source blending for a clear sheet; see decision 1.
- **ADR 0011** (cache): eviction by suffix and key group; partial-file sweeps; the gallery's
  caches beside the import cache.
- **ADR 0014 / 0015** (WebGPU, web runtime): alpha, `renderOffscreenAsync`, the thumbnail worker
  module, the import queue, OPFS v2.

## Addendum (2026-11-13): pictures keyed by their drawing

Picture keys hashed the app's version, so every update drew every picture in every folder again,
though nothing in them had changed; a folder opened just after 0.5.0 was installed redrew all
1,862 of its pictures, and its gallery changed for over 30 s. Keys now carry `kPictureDrawing`
(`core/offscreen_view.h`), bumped only when pictures are drawn differently. On the Mac drawing 1
keeps the key 0.5.0 gave (`"0.5.0|1"`); in the browser, which keyed pictures by the cache file's
version alone and so never drew them again, drawing 1 adds nothing to the key. A golden test holds
each drawing to the thumbnail goldens: new goldens need a new drawing.

## Addendum (2026-12-05): the folder opened first, live, and a scan that says what it cannot read

A folder connected from a network volume (an rclone NFS mount of an S3 bucket) showed the root's
title, "0 files" and nothing else when one of its folders was opened. The gallery waited for a
walk of the whole connected folder, one request to the server per folder, before it showed
anything, and dropped the folder asked for, since it was not in the empty tree it stood in for.
A root that could not be listed (`FTS_DNR`) was taken for an empty folder, and kept as its listing.

- **The folder opened is listed first.** `library::scan` takes `ScanOptions::first`: it lists that
  folder whole, then each folder around it out to the root, leaving out what it listed, telling
  `listed` as each is done (`geo_library_scan_from`). Before anything, it names the folders in
  each of those folders, as pending entries in one batch, so every folder's place among its
  neighbours is known from the start. A whole rescan (`geo_library_scan`) is as before.
- **The walk reads folders in bulk.** `fts` gave way to a walk of its own that reads each folder
  with `getattrlistbulk`: names, kinds, sizes and times many at once, one call rather than a
  `stat` for each file, which on NFS is a `READDIRPLUS` rather than a request per file. It never
  follows a link under the root, but follows a root that is one. Locally it is as fast as `fts`
  was (24–26 ms against 25–27 ms for 15,208 entries; `Docs/measurements/gallery/deep-folder.md`).
- **What cannot be read is said.** A root that cannot be read is an error, shown in place of its
  contents with what to do about it, and nothing is kept. A folder or file under it that cannot
  be read is left out, listed as an empty folder where it is one, and counted: the subtitle says
  "· 3 unreadable". A scan stops at its 20,000th file rather than walking on.
- **The gallery grows in place.** `Tree::append` and `Gallery::addEntries` add what a scan finds as
  it finds it: every file keeps its number, and the folder in view, what is selected and peeked,
  and the search stay. A folder asked for before it is listed is remembered: the masthead shows
  its name and "Reading…" at once, and its contents as they come ("Reading… 120 files").
- **Colours depend only on the folders around a folder.** A folder's colour was its turn among
  every family in the tree before it, so a folder listed first would change colour as the rest
  came, and pictures, which are drawn in their folder's colour, would be drawn twice. A folder's
  turn is now its parent's moved on by one and by where it stands among its parent's folders:
  neighbours still differ. While a tree is listed, a file is wanted only once every folder around
  its own knows its folders (`Folder::settled`), so each picture is drawn once, in its colour for
  good. Pictures are drawn again once, as `kPictureDrawing` 3 draws them again anyway.
- **The Mac app** runs a first listing on a thread of its own (a hard mount can hold a read for as
  long as the server takes), hands each batch to the main queue, settles when the folder in view
  is listed whole, and stops if the folder is disconnected. A folder with a kept listing shows it
  and rescans in the background, as before. `GEOMETRYVIEW_SCAN_DELAY_MS` waits before each folder
  is read, to try a slow disk; `gcli library … --scan-only [--first <folder>]` times a listing.
- **The browser** shows the folder asked for, by name, and "Reading…" while it walks; it still
  adds the walk's entries at its end. Streaming them is left for later. Network volumes' imports
  are the next addendum's.

## Addendum (2026-12-05): files on network volumes

A file on a network volume was imported as a local one: keyed by its device and inode numbers,
which the volume numbers afresh each time it is mounted, so every remount imported the whole
gallery again; mapped by the helper where it was, so each page was a request to the server, and
one that failed ended the helper with SIGBUS; locked with `flock`, which NFS may refuse or ignore;
and, when anything failed, kept as "damaged" for good, though the server might only have been
slow for a moment.

- **Which volumes.** `ipc::volumeOf` asks `statfs`: a volume without `MNT_LOCAL`, or one whose
  kind reaches elsewhere though it says it is local (`nfs`, `smbfs`, `afpfs`, `webdav`, `cifs`,
  `ftp` and FUSE's, as rclone and macFUSE make), is a network volume. External disks, APFS
  volumes and cloud folders kept on this disk (`~/Library/CloudStorage`) are local.
  `GEOMETRYVIEW_NETWORK_PATHS`, folders separated by colons, puts files under them on a network
  volume mounted from "test", for tests and measurement.
- **A key that survives a remount.** On a network volume the identity hashed is
  `path|net|<what the volume is mounted from>|size|mtime|kVersion`, with the mesh revision for an
  STL, rather than the device and inode. The pictures and facts of a gallery are keyed by the
  cache file's name, so they follow: a remount imports and draws nothing again. A local file's key
  is byte for byte what it was, so no local cache is made again. The launcher's and the page's keys
  never used the inode.
- **Copied before it is read.** A network file of at most 1 GB (`ImportPaths::networkCopyBytes`)
  is copied into the cache folder in one sequential read (8 MB at a time, with read-ahead on,
  checking for a cancel between), unlinked as soon as it is made, and the helper is given the copy:
  it maps a local file, and the server sees one long read rather than page faults in whatever
  order the parser takes. A larger file is mapped where it is, as before.
- **A lock in the cache.** The service locks `<key>.geoblob.lock` beside the cache file, not the
  source. Locks count with their entry in eviction (`kBlobSuffixes`), and are empty.
- **A helper that stops answering is stopped.** A network file's helper that says nothing for
  600 s (`ImportPaths::helperSilenceSeconds`) is killed. A local file's helper has no limit, as
  before: a large STEP file can parse for minutes before its first word, and a local read can't
  stall.
- **Failing for a moment is not failing.** An import of a network file is *transient*
  (`ImportOutcome::transient`) when the source could not be opened or read for a reason that may
  pass (`EIO`, `ETIMEDOUT`, `ESTALE`, `EAGAIN`, a network or connection error; `ipc::isTransient`),
  when its helper was stopped for silence, when it ended with SIGBUS reading a file mapped where
  it was, or when its copy could not be written, as on a full disk. It is tried again after 2 s and after 10 s (`ImportPaths::retrySeconds`), and a cancel
  during a wait ends it at once. One that showed a segment is not tried again, since its segments
  would show twice. A transient failure still shows as failed, but is not written down: the next
  launch tries the file again. Anything else fails as before, and is kept.
- **What remains.** A read the server never answers holds its import, as any read of that volume
  does, until the volume answers or macOS's "server connections interrupted" sheet disconnects it;
  then it fails with an error, transiently. A STEP file's structure pass and its import each copy
  it; rclone's own cache usually answers the second. The copy shows no progress of its own. The
  measured costs are in `Docs/measurements/gallery/network-volumes.md`.
