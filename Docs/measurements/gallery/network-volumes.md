# Files on network volumes (2026-12-05)

ADR 0017, addendum "files on network volumes". This Mac has no network volume this work may use,
and serving one (`nfsd`) would change the system's settings, so the network is not measured here:
`GEOMETRYVIEW_NETWORK_PATHS` puts a local folder "on a network volume", which measures what the new
path adds on top of the network's own reads (the copy, the lock, the checks), not the reads.

## What a network file costs on top of its reads

`gcli library` (release build) importing a folder of two hard links, `stl10m.stl` (500 MB) and
`rack100k.step` (75 MB, so a structure pass and an import), into an empty cache with one slot,
five runs of each, alternating. The machine was busy with other work (load average 94), so the
spread is wide.

| Path | Runs (s) | Median (s) |
|---|---|---|
| Local, as before | 2.48, 2.55, 2.56, 2.74, 3.08 | 2.56 |
| Network: copied, then imported | 2.61, 2.69, 2.91, 3.17, 3.76 | 2.91 |

About 0.35 s for 650 MB copied (the STEP file twice), near 1.9 GB/s. Reading the same 650 MB over
a network at 100 MB/s takes 6.5 s, whether copied first or mapped, so the copy costs a few percent
of a network import, and in exchange the server sees one sequential read and the helper can't die
of a page it could not read.

Each cache entry gains an empty lock file (`<key>.geoblob.lock`); no copy is left behind.

## Behaviour, by test

`Tests/unit/import_job_test.cpp` and `service_test.cpp`, with fake helpers:

- A local file's key is unchanged and changes with its inode; a network file's survives a new
  inode (the remount) and changes when the file is edited.
- A network file imports from a copy that is gone afterwards, and comes from the cache next time.
- A network file's silent helper is stopped after the limit and run three times in all; a local
  file's silent helper is not stopped.
- SIGBUS on a network file mapped in place is transient and retried; on a local file it is
  "damaged", once.
- A cancel during the wait before a retry ends the import at once.
- A network file that failed transiently shows as failed, is not written down, and imports on the
  next launch.
- An import waits while another process holds its lock in the cache.

## On the user's mount

To do with the user: open a folder of the rclone mount twice, unmounting and mounting it between,
and check `helpers` stays 0 the second time (`gcli library … ` prints it), and that a file read
while the server is stopped fails, and imports once it is back.
