#!/usr/bin/env python3
"""Writes a deep library of small STL files, to try the gallery on a large tree: folders of folders
of families, each family a few parts. The default is 12 x 10 x 10 families of 10 parts, 12,000
files under 1,332 folders, each part a tetrahedron of its own size.

    Tools/make_library_tree.py <folder> [--shape 12x10x10] [--parts 10]

The folder must not exist yet. To try a slow disk, run the app with GEOMETRYVIEW_SCAN_DELAY_MS.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path


def tetrahedron(size: float) -> str:
    corners = [(0.0, 0.0, 0.0), (size, 0.0, 0.0), (0.0, size * 0.8, 0.0), (0.0, 0.0, size * 0.6)]
    faces = [(0, 2, 1), (0, 1, 3), (0, 3, 2), (1, 2, 3)]
    lines = ["solid part"]
    for face in faces:
        lines += ["facet normal 0 0 0", "outer loop"]
        lines += [f"vertex {x:g} {y:g} {z:g}" for x, y, z in (corners[i] for i in face)]
        lines += ["endloop", "endfacet"]
    lines.append("endsolid part")
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("folder", type=Path)
    parser.add_argument("--shape", default="12x10x10", help="folders at each depth, as AxBxC")
    parser.add_argument("--parts", type=int, default=10, help="parts in each family")
    args = parser.parse_args()
    if args.folder.exists():
        print(f"{args.folder} exists already", file=sys.stderr)
        return 1
    shape = [int(n) for n in args.shape.split("x")]
    files = 0
    families = [args.folder]
    for depth, count in enumerate(shape):
        families = [parent / f"{'abcdefgh'[depth]}{i:02}" for parent in families for i in range(count)]
    for f, family in enumerate(families):
        family.mkdir(parents=True)
        for p in range(args.parts):
            size = 5.0 + (f * args.parts + p) % 97
            (family / f"part_{p:02}.stl").write_text(tetrahedron(size))
            files += 1
    print(f"{files} files in {len(families)} families under {args.folder}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
