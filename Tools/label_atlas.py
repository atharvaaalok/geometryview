#!/usr/bin/env python3
"""Makes the labels' glyph atlas (ADR 0020, decision 7): a signed distance field of every glyph a
label can draw, from IBM Plex Mono Medium, so every surface draws the same ones at any size.

Plex Mono has no Greek and neither drafting sign. Greek capitals shaped as Latin ones, and Δ, Ω, μ,
ο and π, are drawn from Plex's own; the rest, and ⌀ and ∠, from DejaVu Sans Mono, brought to Plex's
cap height and centred in its advance.

Writes Engine/render/label_atlas.png (8-bit grey, a cell a glyph in code point order) and
Engine/render/label_glyphs.h (the code points, the cell metrics and each glyph's ink bounds). Run it again after changing
either font or the set; its output is the same bytes for the same input.

Usage: Tools/label_atlas.py
"""

import io
import os
import sys

import numpy as np
from fontTools.pens.basePen import BasePen
from fontTools.ttLib import TTFont
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLEX = os.path.join(ROOT, "ThirdParty/ibm-plex-mono/IBMPlexMono-Medium.ttf")
DEJAVU = os.path.join(ROOT, "ThirdParty/dejavu-sans-mono/DejaVuSansMono.ttf")
OUT_PNG = os.path.join(ROOT, "Engine/render/label_atlas.png")
OUT_HEADER = os.path.join(ROOT, "Engine/render/label_glyphs.h")

EM = 32  # pixels to the em in the atlas
RANGE = 6.0  # pixels of distance either side of an edge that the field holds
CELL_W, CELL_H = 28, 50
COLUMNS = 32
ADVANCE, ASCENT, DESCENT = 0.6, 1.025, 0.275  # Plex Mono's, in ems (gallery/text.h)
PAD_X = (CELL_W - ADVANCE * EM) / 2
BASELINE = (CELL_H - (ASCENT + DESCENT) * EM) / 2 + ASCENT * EM  # from the cell's top
CURVE_STEPS = 10

GREEK_AS_LATIN = {0x391: "A", 0x392: "B", 0x395: "E", 0x396: "Z", 0x397: "H", 0x399: "I",
                  0x39A: "K", 0x39C: "M", 0x39D: "N", 0x39F: "O", 0x3A1: "P", 0x3A4: "T",
                  0x3A5: "Y", 0x3A7: "X", 0x3BF: "o"}
GREEK_FROM_PLEX = {0x394: 0x2206, 0x3A9: 0x2126, 0x3BC: 0x00B5, 0x3C0: 0x03C0}


def code_points():
    points = list(range(0x20, 0x7F)) + list(range(0xA0, 0x180))
    points += [c for c in range(0x391, 0x3AA) if c != 0x3A2] + list(range(0x3B1, 0x3CA))
    points += [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x2032, 0x2033,
               0x20AC, 0x2190, 0x2191, 0x2192, 0x2193, 0x2212, 0x221A, 0x221E, 0x2220, 0x2248,
               0x2260, 0x2264, 0x2265, 0x2300]
    return sorted(set(points))


class Segments(BasePen):
    """An outline flattened to straight segments, in font units."""

    def __init__(self, glyph_set):
        super().__init__(glyph_set)
        self.segments = []
        self.start = self.at = None

    def _moveTo(self, p):
        self.start = self.at = p

    def _lineTo(self, p):
        if p != self.at:
            self.segments.append((self.at, p))
        self.at = p

    def _qCurveToOne(self, p1, p2):
        p0 = self.at
        for k in range(1, CURVE_STEPS + 1):
            t = k / CURVE_STEPS
            q = ((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
                 (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1])
            self._lineTo(q)

    def _curveToOne(self, p1, p2, p3):
        p0 = self.at
        for k in range(1, CURVE_STEPS + 1):
            t = k / CURVE_STEPS
            u = 1 - t
            q = (u ** 3 * p0[0] + 3 * u * u * t * p1[0] + 3 * u * t * t * p2[0] + t ** 3 * p3[0],
                 u ** 3 * p0[1] + 3 * u * u * t * p1[1] + 3 * u * t * t * p2[1] + t ** 3 * p3[1])
            self._lineTo(q)

    def _closePath(self):
        if self.at is not None and self.start is not None:
            self._lineTo(self.start)

    _endPath = _closePath


class Source:
    def __init__(self, path):
        self.font = TTFont(path)
        self.cmap = self.font.getBestCmap()
        self.glyphs = self.font.getGlyphSet()
        self.upm = self.font["head"].unitsPerEm

    def segments(self, code_point):
        pen = Segments(self.glyphs)
        self.glyphs[self.cmap[code_point]].draw(pen)
        return pen.segments

    def advance(self, code_point):
        return self.font["hmtx"].metrics[self.cmap[code_point]][0] / self.upm

    def cap_height(self):
        pen = Segments(self.glyphs)
        self.glyphs[self.cmap[ord("H")]].draw(pen)
        return max(max(a[1], b[1]) for a, b in pen.segments) / self.upm


def outline(code_point, plex, dejavu):
    """The glyph's segments in ems, the origin at its pen position on the baseline."""
    if code_point in GREEK_AS_LATIN:
        code_point = ord(GREEK_AS_LATIN[code_point])
    code_point = GREEK_FROM_PLEX.get(code_point, code_point)
    if code_point in plex.cmap:
        return [((a[0] / plex.upm, a[1] / plex.upm), (b[0] / plex.upm, b[1] / plex.upm))
                for a, b in plex.segments(code_point)], "plex"
    if code_point in dejavu.cmap:
        scale = plex.cap_height() / dejavu.cap_height()
        shift = (ADVANCE - dejavu.advance(code_point) * scale) / 2
        k = scale / dejavu.upm
        return [((a[0] * k + shift, a[1] * k), (b[0] * k + shift, b[1] * k))
                for a, b in dejavu.segments(code_point)], "dejavu"
    sys.exit(f"no font has U+{code_point:04X}")


def distance_field(segments):
    """The cell's signed distance in pixels, positive inside, by the nonzero rule."""
    ys, xs = np.mgrid[0:CELL_H, 0:CELL_W].astype(np.float64)
    px = (xs + 0.5).ravel()
    py = (ys + 0.5).ravel()
    if not segments:
        return np.full((CELL_H, CELL_W), -RANGE)
    seg = np.array([[a[0], a[1], b[0], b[1]] for a, b in segments], dtype=np.float64)
    ax = seg[:, 0] * EM + PAD_X
    ay = BASELINE - seg[:, 1] * EM
    bx = seg[:, 2] * EM + PAD_X
    by = BASELINE - seg[:, 3] * EM
    dx, dy = bx - ax, by - ay
    length2 = np.maximum(dx * dx + dy * dy, 1e-12)
    rx = px[:, None] - ax[None, :]
    ry = py[:, None] - ay[None, :]
    t = np.clip((rx * dx + ry * dy) / length2, 0.0, 1.0)
    ex = rx - t * dx
    ey = ry - t * dy
    distance = np.sqrt((ex * ex + ey * ey).min(axis=1))
    # Winding: a ray to +x crosses each segment that spans the pixel's row.
    cross = dx[None, :] * ry - dy[None, :] * rx
    upward = (ay[None, :] <= py[:, None]) & (by[None, :] > py[:, None]) & (cross > 0)
    downward = (by[None, :] <= py[:, None]) & (ay[None, :] > py[:, None]) & (cross < 0)
    winding = upward.sum(axis=1) - downward.sum(axis=1)
    signed = np.where(winding != 0, distance, -distance)
    return signed.reshape(CELL_H, CELL_W)


def main():
    plex, dejavu = Source(PLEX), Source(DEJAVU)
    points = code_points()
    rows = (len(points) + COLUMNS - 1) // COLUMNS
    atlas = np.zeros((rows * CELL_H, COLUMNS * CELL_W), dtype=np.uint8)
    borrowed = []
    ink = []  # each cell's texels inside its glyph: their bounds, packed as the header says
    for i, code_point in enumerate(points):
        segments, source = outline(code_point, plex, dejavu)
        if source == "dejavu":
            borrowed.append(code_point)
        field = distance_field(segments)
        value = np.clip(0.5 + field / (2 * RANGE), 0.0, 1.0)
        r, c = divmod(i, COLUMNS)
        cell = np.round(value * 255)
        atlas[r * CELL_H:(r + 1) * CELL_H, c * CELL_W:(c + 1) * CELL_W] = cell
        rows_in, columns_in = np.nonzero(cell >= 128)
        if len(rows_in):
            ink.append(int(columns_in.min()) | int(rows_in.min()) << 8 |
                       (int(columns_in.max()) + 1) << 16 | (int(rows_in.max()) + 1) << 24)
        else:
            ink.append(0)
    image = Image.fromarray(atlas, mode="L")
    buffer = io.BytesIO()
    image.save(buffer, format="PNG", optimize=True)
    with open(OUT_PNG, "wb") as out:
        out.write(buffer.getvalue())

    lines = []
    for k in range(0, len(points), 10):
        lines.append("    " + ", ".join(f"0x{p:04X}" for p in points[k:k + 10]) + ",")
    bounds = []
    for k in range(0, len(ink), 6):
        bounds.append("    " + ", ".join(f"0x{b:08X}" for b in ink[k:k + 6]) + ",")
    header = f"""// The labels' glyph atlas: what each cell of label_atlas.png holds. Made by Tools/label_atlas.py,
// with label_atlas.png; don't edit either by hand.
#pragma once

#include "base/types.h"

#include <array>

// clang-format off
namespace geo::render {{

/// The atlas is a signed distance field: a texel's value is 0.5 on a glyph's edge, more inside,
/// and changes by 1 / (2 * kLabelAtlasRange) a pixel, at kLabelAtlasEm pixels to the em.
inline constexpr float kLabelAtlasEm = {EM}.0f;
inline constexpr float kLabelAtlasRange = {RANGE}f;
/// Each glyph's cell, in pixels, kLabelAtlasColumns to a row in code point order; the pen
/// starts kLabelCellPenX from its left, on a baseline kLabelCellBaseline from its top.
inline constexpr u32 kLabelCellWidth = {CELL_W};
inline constexpr u32 kLabelCellHeight = {CELL_H};
inline constexpr u32 kLabelAtlasColumns = {COLUMNS};
inline constexpr float kLabelCellPenX = {PAD_X:.1f}f;
inline constexpr float kLabelCellBaseline = {BASELINE:.1f}f;
inline constexpr u32 kLabelAtlasWidth = {COLUMNS * CELL_W};
inline constexpr u32 kLabelAtlasHeight = {rows * CELL_H};

/// The code points the atlas holds, ascending: Latin-1, Latin Extended-A, Greek, and the signs
/// labels use most.
inline constexpr std::array<u32, {len(points)}> kLabelGlyphs = {{
{chr(10).join(lines)}
}};

/// Where each glyph's ink is in its cell: the bounds of the texels inside it, in atlas pixels,
/// the left, top, right and bottom a byte each from the low (right and bottom past the last), or
/// 0 for a glyph with none. A label is drawn only that far, and as far round as its halo reaches.
inline constexpr std::array<u32, {len(ink)}> kLabelInkBounds = {{
{chr(10).join(bounds)}
}};

}} // namespace geo::render
// clang-format on
"""
    with open(OUT_HEADER, "w") as out:
        out.write(header)
    print(f"{len(points)} glyphs, {len(borrowed)} from DejaVu Sans Mono; "
          f"{atlas.shape[1]}x{atlas.shape[0]}, {len(buffer.getvalue())} bytes")


if __name__ == "__main__":
    main()
