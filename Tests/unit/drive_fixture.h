// A small assembly for image tests: a drive's worth of named boxes, imported into a cache file.
#pragma once

#include "engine.h"
#include "step/step_import.h"
#include "step_fixture.h"

#include <cstdlib>
#include <doctest/doctest.h>
#include <format>
#include <string>
#include <unistd.h>
#include <vector>

namespace geo::test {

// A drive's worth of named boxes: names that suggest materials, and two that tell nothing.
inline std::string driveStep() {
    test::StepWriter writer;
    const int root = writer.assembly("drive");
    const auto add = [&](const std::string& name, std::array<double, 3> size,
                         std::array<double, 3> at) {
        const int shape = writer.box({0, 0, 0}, size);
        writer.place(root, writer.part(name, shape), shape, at);
    };
    add("housing", {40, 30, 6}, {0, 0, 0});
    add("Stator_Core", {10, 10, 14}, {3, 3, 6});
    add("winding", {6, 6, 20}, {16, 4, 6});
    add("Magnet 1", {8, 8, 8}, {26, 18, 6});
    add("widget", {12, 6, 10}, {4, 20, 6});
    add("gizmo", {6, 12, 4}, {30, 2, 6});
    return writer.text();
}

// The source ids of the housing's faces, as "#n": it is the first box written, and a box's faces go
// bottom, top, front, back, left, right.
inline std::vector<std::string> housingFaces() {
    const std::string text = driveStep();
    std::vector<std::string> faces;
    for (usize at = text.find("=ADVANCED_FACE("); at != std::string::npos && faces.size() < 6;
         at = text.find("=ADVANCED_FACE(", at + 1)) {
        const usize hash = text.rfind('#', at);
        faces.push_back(text.substr(hash, at - hash));
    }
    REQUIRE(faces.size() == 6);
    return faces;
}

// An annotation layer over the drive, with every tone: one on each part but the housing, and two on
// faces of the housing, its top and its front, so the rest of it is quiet.
inline std::string driveTones() {
    const std::vector<std::string> faces = housingFaces();
    const auto part = [](const char* id, const char* name, const char* tone) {
        return std::format(
            R"({{"id": "{}", "title": "{}", "emphasis": [{{"target": {{"names": ["drive", "{}"]}},
             "tone": "{}"}}]}})",
            id, name, name, tone);
    };
    const auto face = [](const char* id, const std::string& face, const char* tone) {
        return std::format(
            R"({{"id": "{}", "title": "Housing {}", "emphasis": [{{"target": {{"names": ["drive",
             "housing"], "faces": ["{}"]}}, "tone": "{}"}}]}})",
            id, id, face, tone);
    };
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "tones",
        "title": "Every tone", "items": [{}, {}, {}, {}, {}, {}, {}]}})",
                       part("stator", "Stator_Core", "critical"),
                       part("winding", "winding", "caution"), part("magnet", "Magnet 1", "accent"),
                       part("widget", "widget", "note"), part("gizmo", "gizmo", "partner"),
                       face("top", faces[1], "reference"), face("front", faces[2], "critical"));
}

// An annotation layer to focus over the drive: the stator core and its winding as one item, and the
// housing's front face as another.
inline std::string driveFocus() {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "focus", "title": "Focus",
        "items": [
          {{"id": "core", "title": "Core", "emphasis": [
            {{"target": {{"names": ["drive", "Stator_Core"]}}, "tone": "caution"}},
            {{"target": {{"names": ["drive", "winding"]}}, "tone": "partner"}}]}},
          {{"id": "front", "title": "Front", "emphasis": [
            {{"target": {{"names": ["drive", "housing"], "faces": ["{}"]}}, "tone": "critical"}}]}}]}})",
                       housingFaces()[2]);
}

// A layer of shapes over the drive, every kind drawn as lines and every role, each partly behind a
// part: a line through the stator core and the winding, the winding's axis, a ring round the
// magnet, a limit round the widget, the housing's width, and a point on the gizmo.
inline std::string driveShapes() {
    return R"({"schema": "geometryview.annotations/1", "id": "shapes", "title": "Shapes",
        "items": [
          {"id": "through", "title": "Through", "tone": "critical", "shapes": [
            {"kind": "polyline", "points": [[-6, 8, 13], [46, 8, 13]]}]},
          {"id": "axis", "title": "Winding axis", "tone": "accent", "shapes": [
            {"kind": "axis", "from": [19, 7, 0], "to": [19, 7, 26]}]},
          {"id": "ring", "title": "Ring", "tone": "caution", "shapes": [
            {"kind": "circle", "center": [30, 22, 10], "normal": [0, 0, 1], "radius": 7,
             "role": "result"}]},
          {"id": "envelope", "title": "Envelope", "tone": "note", "shapes": [
            {"kind": "box", "min": [2, 18, 6], "max": [18, 28, 18], "role": "limit"}]},
          {"id": "width", "title": "Width", "tone": "reference", "shapes": [
            {"kind": "dimension", "from": [0, -5, 0], "to": [40, -5, 0], "role": "measure",
             "text": "40"}]},
          {"id": "probe", "title": "Probe", "tone": "partner", "shapes": [
            {"kind": "point", "at": [33, 8, 10]}]}]})";
}

// Section planes over the drive: one oblique cut through its middle, facing the default view, and a
// box of six around the middle of it.
inline std::vector<GeoPlane> driveObliqueCut() {
    return {{{20.0, 15.0, 10.0}, {1.0, -1.0, 1.0}}};
}
inline std::vector<GeoPlane> driveBoxCut() {
    return {{{8.0, 0.0, 0.0}, {-1.0, 0.0, 0.0}},  {{32.0, 0.0, 0.0}, {1.0, 0.0, 0.0}},
            {{0.0, 2.0, 0.0}, {0.0, -1.0, 0.0}},  {{0.0, 24.0, 0.0}, {0.0, 1.0, 0.0}},
            {{0.0, 0.0, -1.0}, {0.0, 0.0, -1.0}}, {{0.0, 0.0, 12.0}, {0.0, 0.0, 1.0}}};
}

// A row of three bolts, one part placed three times along x, on a plate: for stepping through a
// part's placements. `bolt` gets the bolt's product definition.
inline std::string boltRowStep(int& bolt) {
    test::StepWriter writer;
    const int root = writer.assembly("row");
    const int boltShape = writer.box({0, 0, 0}, {4, 4, 12});
    bolt = writer.part("bolt", boltShape);
    for (const double x : {0.0, 20.0, 40.0}) {
        writer.place(root, bolt, boltShape, {x, 0, 0});
    }
    const int plateShape = writer.box({0, 0, 0}, {50, 10, 2});
    writer.place(root, writer.part("plate", plateShape), plateShape, {-3, -3, -2});
    return writer.text();
}

// Imports STEP `text` into a cache file of its own, whose path it returns.
inline std::string importStepText(const std::string& text, const char* workerPath) {
    char path[] = "/tmp/geogoldenXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::StepOptions options;
    options.workerPath = workerPath;
    import::StepStats stats;
    std::string error;
    const bool ok = import::importStep({reinterpret_cast<const u8*>(text.data()), text.size()}, fd,
                                       nullptr, options, stats, error);
    close(fd);
    REQUIRE_MESSAGE(ok, error);
    return path;
}

inline std::string importDrive(const char* workerPath) {
    return importStepText(driveStep(), workerPath);
}

} // namespace geo::test
