"""Writes Tests/data/tangent_block.step, the fixture for tangent edges (ADR 0009).

Two bodies, each with faces that meet smoothly, as fillets meet the faces they round:

- A block 60 along X, 40 across and 20 tall, its top at z = 0, centred on the origin. Its four
  vertical edges are rounded R8, then its whole top border R5, so the top is smooth all round:
  every edge of the fillets is tangent. Its bottom border stays sharp, a crease all round.
- A ring beside it, centred at x = 90: outside diameter 80, inside 60, 18 tall, its top at z = 0,
  with all four circular edges rounded R1.5, as a bearing's rings are.

    python3 Tools/make_tangent_fixture.py

Needs build123d (MIT). The date in the header is fixed, so writing it again gives the same file
for the same build123d.
"""

import pathlib
import re
import sys

from build123d import Align, Axis, Box, Compound, Cylinder, GeomType, Pos, export_step, fillet

OUT = pathlib.Path(__file__).resolve().parent.parent / "Tests" / "data" / "tangent_block.step"


def block():
    part = Box(60, 40, 20, align=(Align.CENTER, Align.CENTER, Align.MAX))
    part = fillet(part.edges().filter_by(Axis.Z), radius=8)
    return fillet(part.edges().group_by(Axis.Z)[-1], radius=5)


def ring():
    part = Cylinder(40, 18) - Cylinder(30, 18)
    part = fillet(part.edges().filter_by(GeomType.CIRCLE), radius=1.5)
    return Pos(90, 0, -9) * part


def main():
    model = Compound(children=[block(), ring()])
    export_step(model, str(OUT))
    text = OUT.read_text()
    text = re.sub(r"FILE_NAME\('[^']*','[^']*'", "FILE_NAME('tangent_block','2026-12-05T00:00:00'",
                  text, count=1)
    OUT.write_text(text)
    print(f"{OUT}: {OUT.stat().st_size} bytes", file=sys.stderr)


if __name__ == "__main__":
    main()
