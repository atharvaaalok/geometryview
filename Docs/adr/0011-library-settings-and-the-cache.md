# ADR 0011: A lazy library, editable bindings, and a cache with a budget

Status: accepted. M7's exit criteria are met, with one verified only by design; see below.

## Decisions

**The library lists folders, never files.** Connected folders are security-scoped bookmarks in
the user's defaults. They are resolved at launch with security scope, so the sandboxed app keeps
access across relaunches. The tree is an outline of `FileNode`s:
- a folder lists its children only when first opened, with the directory flag prefetched in the
  listing;
- only subfolders and STEP and STL files are shown;
- no file is ever opened to fill the tree.

**FSEvents keeps it current.** One stream watches the connected folders and every open file,
wherever it is. When a folder's contents change, its listing is dropped and read again. When an
open file changes, it is opened again. The cache key includes the size and modification time, so
the edit imports afresh, and the old entry ages out of the cache.

**Bindings are data, edited in Settings.**
- **Keys**: a `KeyMap` of named actions, which the viewport, the shortcut sheet and Settings all
  read. A new key is refused if another action already uses it, naming that action. Command
  shortcuts are refused too, since they belong to the menus, and so are modifiers on a held key,
  whose release would come apart from the key's.
- **Mouse**: Settings gives each of rotate, pan and dolly its own button, so choosing a taken
  button swaps the two. Shift or Space with the rotate button always pans, for trackpads and mice
  without a middle button. The engine's existing mouse table now crosses the C API, with whether
  the wheel zooms toward the pointer or the centre, its direction and its speed.

**The cache has a budget.** It may hold 5% of its volume's free space, at most 20 GB. After a
fresh import, a background task deletes the least recently used entries, each with its
refinements, sparing open files. A cache hit touches its file to record the use, since
modification time is what macOS keeps reliably.

## Exit criteria

| Criterion | Result |
|---|---|
| A 97k-file tree loads on demand, with no file reads | CADBench, 109,204 files: the root lists in 1.9 ms and the largest folder, 3,000 files, in 16 ms. Only folders are listed |
| Access survives relaunch | Security-scoped bookmarks are saved and resolved with scope at launch. **Not verified end to end**: that needs a person choosing a folder in an open panel, which automation cannot do in the sandbox |
| An edited file reloads | Touching an open file imported it again: the trace shows a second "scene ready" |
| All bindings editable | Every key action, including the held hide and ghost keys; the button for each drag gesture; zoom direction, centre and speed |
| Conflicts caught | A key in use, Command shortcuts, and modifiers on held keys are refused, with a message naming the problem |

## Deferred

- **Settings for rendering defaults.** The Look card already holds the look, which is remembered,
  so Settings does not repeat it.
- **A test target for the Swift layer.** The key map's conflict rules have no unit tests. The
  rules are short and were checked by reading.

## Addendum (2026-11-09): Folders and Recent, the same on every platform

The Library was connected folders on the Mac and, in the browser and on the iPhone, the files the
browser had kept. It is now both, the same everywhere: **Folders**, connected folders as trees read
a level at a time when they open, and **Recent**, the twelve files opened last. The first page,
the Library card and the toolbar each have the two ways in, Open files and Connect a folder, and a
dropped folder connects. `Web/viewer/library-rows.js` and `App/Sources/Library/LibraryRows.swift`
decide the rows alike; `library-rows.js` has tests.

- **Mac.** Folders and recent files are security-scoped bookmarks. Folders list off the main
  thread; one whose bookmark fails stays, marked missing, until disconnected. A recent file's
  bookmark is resolved only when it is chosen. The card is the structure tree's own table, rows
  and cells, in place of an outline view with system rows.
- **Browser.** `library-store.js` reaches folders through the File System Access API where there
  is one (handles kept in IndexedDB; a folder needing permission again shows Reconnect), and
  otherwise for the visit, from a folder input or a dropped folder. Recent is kept in IndexedDB. A
  file leaving Recent takes its kept import with it unless it is open, so what the browser keeps is
  bounded by Recent, where before nothing was ever deleted.
- **iPhone.** `ShellLibrary.swift` shows the system's pickers for files and folders, keeps folders
  as bookmarks, and the shell serves a folder's listing and files by a random id, never anything
  outside it. The loopback server now uses the same port each launch (47701, or any if taken): on
  a new port each launch the page's storage, its kept imports among it, was a stranger's.

Measured in headless Chrome (`test=library`): a file from a connected folder imports in 475 ms and
reopens from Recent in 5 ms, from the kept import; with the Library showing, 0 frames are drawn
while nothing happens, with either way of reaching folders.


## Addendum: the gallery's caches (2026-11-11, ADR 0017)

- Eviction counts any suffixes it is given and groups a key's files: a cache file with its
  refinements, or a file's pictures with their notes. An entry's use is its main file's time, or
  else its newest file's.
- Partial files from interrupted writes are swept at start once two hours old.
- The gallery keeps facts, pictures and folder listings in `gallery/` beside the import cache, each
  with a budget of its own. Cache files it imports are dated a year back, so they go before any
  file opened.
- In the browser, imports are kept under keys of where a file came from (`library2/`, OPFS v2), and
  evicted least recently used to a share of the quota. A file leaving Recent no longer takes its
  import with it, since a gallery may show it. When it is removed from Recent by hand, its import
  goes too.

## Addendum (2026-12-05): a revision for mesh imports alone

The cache version (`kVersion`) says how a cache file is laid out, and a new one imports every file
again. When only how a mesh file is made into one changes, as when noise islands joined the
surface around them (ADR 0009), STEP files' caches are still right, and a STEP file can take
minutes to import.

- **`kMeshImportRevision`** (`Import/format/blob.h`, now 2: 1 for the islands, 2 for triangles'
  numbers in the file, ADR 0021, released together) is part of an STL file's cache key, and
  of no other's: `cachePathFor` adds `|m2`, the launcher's key `\0m2`, and the page's kept-import
  key (`keyOf`) the number, only when above 0, so a key made before revisions existed is the same
  for revision 0. The kind is told by the extension, as everywhere else here, never by opening the
  file.
- The page's older OPFS library (`library/`) notes the revision an import was made with, and an STL
  import without it is not used.
- `cache-version.test.mjs` checks the launcher's and page's revision against `blob.h`;
  `import_job_test.cpp` checks that a STEP file's key is unchanged and an STL file's, in either
  case, carries it.

