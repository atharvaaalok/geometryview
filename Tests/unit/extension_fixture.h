// Extensions' drawings and appearances over the drive (ADR 0023), for the golden pictures and for
// the WebGPU renderer against Metal: one set of scenes, so a change both draw alike still shows.
#pragma once

#include "drive_fixture.h"

#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <string>

namespace geo::test {

// A wavy sheet over [x0, x1] by [y0, y1] at height z, as a drawing's mesh coloured by its height
// through `map`.
inline std::string fieldSheet(double x0, double x1, double y0, double y1, double z,
                              const char* map) {
    constexpr int kSide = 16;
    std::string positions, triangles, values;
    for (int j = 0; j < kSide; ++j) {
        for (int i = 0; i < kSide; ++i) {
            const double u = double(i) / (kSide - 1), v = double(j) / (kSide - 1);
            const double h = 2.5 * std::sin(u * 6.0) * std::cos(v * 4.0);
            positions += std::format("{}{}, {}, {}", positions.empty() ? "" : ", ",
                                     x0 + (x1 - x0) * u, y0 + (y1 - y0) * v, z + h);
            values += std::format("{}{}", values.empty() ? "" : ", ", h);
            if (i + 1 < kSide && j + 1 < kSide) {
                const int a = j * kSide + i, b = a + 1, c = a + kSide, d = c + 1;
                triangles += std::format("{}{}, {}, {}, {}, {}, {}", triangles.empty() ? "" : ", ",
                                         a, b, d, a, d, c);
            }
        }
    }
    return std::format(R"({{"kind": "mesh", "positions": [{}], "triangles": [{}],
        "field": {{"values": [{}], "map": {}, "range": [-2.5, 2.5]}}}})",
                       positions, triangles, values, map);
}

// Drawings over the drive: lines in their own colours, widths, patterns, opacity and hidden looks,
// lifted and standing off; dots of each shape and a cross; fixed text and the label service's;
// meshes, see-through, toned, a phantom and one with no outline or edges; dimensions standing off
// either way; a field over a wavy sheet; and a frame, a dot, text and a legend on the view.
inline std::string driveDrawings() {
    return R"([{"id": "looks", "items": [
        {"kind": "line", "points": [[-6, 8, 13], [46, 8, 13]], "colour": "#d03030", "width": 3},
        {"kind": "line", "points": [[19, 7, 0], [19, 7, 26]], "pattern": "centre",
         "tone": "accent", "hidden": "faint"},
        {"kind": "line", "points": [[2, 18, 6], [18, 18, 6], [18, 28, 6], [2, 28, 6]],
         "closed": true, "colour": "#2060c0", "pattern": [6, 2, 1, 2], "hidden": "over",
         "lift": 2},
        {"kind": "line", "points": [[0, -5, 0], [40, -5, 0]], "colour": "#10a050",
         "opacity": 0.5, "width": 4, "hidden": "hide"},
        {"kind": "point", "at": [33, 8, 10], "colour": "#ff8000", "size": 10},
        {"kind": "point", "at": [30, 22, 10], "shape": "square", "tone": "caution"},
        {"kind": "point", "at": [10, 22, 18], "shape": "diamond", "colour": "#8000ff"},
        {"kind": "point", "at": [36, 0, 20], "shape": "cross", "tone": "critical", "size": 14},
        {"kind": "text", "at": [20, -5, 0], "text": "Fixed 40", "colour": "#d03030",
         "offset": [0, 12]},
        {"kind": "text", "at": [30, 22, 10], "text": "Service", "layout": "service",
         "tone": "caution"},
        {"kind": "mesh", "positions": [42, 2, 0, 52, 2, 0, 47, 12, 0, 47, 6, 14],
         "triangles": [0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3], "colour": "#20a040",
         "opacity": 0.6},
        {"kind": "mesh", "positions": [-6, -14, 0, 2, -14, 0, -2, -6, 0, -2, -10, 12],
         "triangles": [0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3], "tone": "critical"},
        {"kind": "mesh", "positions": [8, 4, 2, 30, 4, 2, 19, 24, 2, 19, 12, 24],
         "triangles": [0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3], "colour": "#2060d0",
         "opacity": 0.35, "cap": false, "edges": {"pattern": "phantom", "width": 1.5,
         "hidden": "faint"}},
        {"kind": "mesh", "positions": [54, 20, 0, 64, 20, 0, 59, 30, 0, 59, 25, 16],
         "triangles": [0, 2, 1, 0, 1, 3, 1, 2, 3, 2, 0, 3], "colour": "#d06020",
         "outline": false, "edges": false},
        {"kind": "dimension", "from": [-6, -14, 0], "to": [52, -14, 0], "offset": 14,
         "colour": "#6040a0"},
        {"kind": "dimension", "from": [64, 20, 0], "to": [64, 30, 0], "offset": -10,
         "text": "10", "tone": "accent", "size": 8},
        {"kind": "line", "points": [[0, 32, 0], [40, 32, 0]], "offset": 6,
         "pattern": "dashed", "colour": "#106080"},
        )" +
           fieldSheet(30, 50, 34, 50, 22, "\"viridis\"") +
           R"(]},
      {"id": "hud", "look": {"anchor": "view"}, "items": [
        {"kind": "line", "points": [[20, 20], [140, 20], [140, 60], [20, 60]], "closed": true,
         "colour": "#202020", "width": 1.5},
        {"kind": "point", "at": [30, 40], "colour": "#d03030", "size": 12},
        {"kind": "text", "at": [40, 40], "text": "On the view", "align": "start",
         "colour": "#202020"},
        {"kind": "legend", "at": [168, 108], "map": "viridis", "range": [-2.5, 2.5],
         "title": "Height", "ticks": 3, "bar": [5, 52], "direction": "right", "size": 7}]}])";
}

// Dimensions and arrows over the drive (protocol 2.3): one standing off below its line, its value
// on the far side; three too short for their arrows inside, drawn outside, the value beside, one on
// a face that comes toward the eye; one standing off to a side given in the model, outward from any
// view; and lines with arrows at their start, their end and both.
inline std::string driveDrawnDimensions() {
    return R"([{"id": "dimensions", "items": [
        {"kind": "dimension", "from": [0, 0, 0], "to": [40, 0, 0], "offset": -10,
         "colour": "#6040a0"},
        {"kind": "dimension", "from": [16, 4, 26], "to": [22, 4, 26], "offset": 16,
         "tone": "accent"},
        {"kind": "dimension", "from": [36, 2, 6], "to": [36, 2, 10], "offset": 14,
         "colour": "#d03030"},
        {"kind": "dimension", "from": [8, 0, 3], "to": [10, 0, 3], "colour": "#208040",
         "hidden": "hide"},
        {"kind": "dimension", "from": [40, 0, 6], "to": [40, 30, 6], "offset": 8,
         "side": [1, 0, 0], "colour": "#106080"},
        {"kind": "line", "points": [[-8, -4, 0], [-8, -4, 16]], "arrows": "end",
         "colour": "#d03030", "width": 2},
        {"kind": "line", "points": [[44, 34, 0], [44, 34, 16], [30, 34, 16]], "arrows": "start",
         "tone": "critical"},
        {"kind": "line", "points": [[24, 30, 22], [40, 30, 22]], "arrows": "both",
         "colour": "#2060c0"}]}])";
}

// The style's quiet look on the housing and the widget, beside dimensions.
inline std::string driveQuiet() {
    return R"([{"id": "quiet", "items": [
        {"target": {"names": ["drive", "housing"]}, "quiet": true},
        {"target": {"names": ["drive", "widget"]}, "quiet": true}]}])";
}

// Fields over the drive, keyed by legends on the view: two wavy sheets above it, one through a
// perceptual map and one through colours of the drawing's own, a legend up the view with its title
// and one across it at given values.
inline std::string driveFields() {
    return R"([{"id": "fields", "items": [)" + fieldSheet(-4, 26, -12, 8, 30, "\"inferno\"") +
           ", " + fieldSheet(34, 62, -12, 8, 30, R"(["#203060", "#f0f0f0", "#c03020"])") +
           R"(]}, {"id": "keys", "items": [
        {"kind": "legend", "at": [10, 10], "map": "inferno", "range": [-2.5, 2.5],
         "title": "Height", "ticks": 5, "bar": [8, 80], "size": 8},
        {"kind": "legend", "at": [150, 122], "map": ["#203060", "#f0f0f0", "#c03020"],
         "range": [-2.5, 2.5], "ticks": [-2.5, 0, 2.5], "bar": [6, 70], "direction": "right",
         "size": 7}]}])";
}

// One of the example styles package's styles (Docs/api/examples/extensions/styles), as its file
// holds it.
inline std::string exampleStyle(const char* name) {
    std::ifstream in(std::format("{}/Docs/api/examples/extensions/styles/styles/{}.json",
                                 GEO_TEST_SOURCE_DIR, name));
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Appearances over the drive: parts in colours of their own, fainter, lit in the style's colour or
// their own, hidden and toned, and a face toned and lit.
inline std::string driveAppearances() {
    return std::format(R"([{{"id": "looks", "items": [
        {{"target": {{"names": ["drive", "housing"]}}, "colour": "#d03030"}},
        {{"target": {{"names": ["drive", "Stator_Core"]}}, "colour": "#2060c0", "opacity": 0.4}},
        {{"target": {{"names": ["drive", "winding"]}}, "lit": true}},
        {{"target": {{"names": ["drive", "widget"]}}, "lit": "#20c040"}},
        {{"target": {{"names": ["drive", "Magnet 1"]}}, "hidden": true}},
        {{"target": {{"names": ["drive", "widget"]}}, "tone": "critical"}},
        {{"target": {{"names": ["drive", "gizmo"]}}, "opacity": 0.6}}]}},
      {{"id": "face", "items": [
        {{"target": {{"names": ["drive", "housing"], "faces": ["{}"]}}, "tone": "accent",
          "lit": true}}]}}])",
                       housingFaces()[1]);
}

} // namespace geo::test
