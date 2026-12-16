// Boxes as the parts of one assembly, for checking cuts through parts that touch, reach into each
// other or enclose a void.
#pragma once

#include "step/step_import.h"
#include "step_fixture.h"

#include <array>
#include <doctest/doctest.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace geo::test {

struct CutBox {
    std::array<double, 3> lo, hi;
    bool cavity = false;
    bool splitTop = false; // its top as two coplanar faces (StepWriter::Solid)
};

/// Imports the boxes, in order, into a cache file. Returns its path.
inline std::string importBoxes(const std::vector<CutBox>& boxes, const char* workerPath) {
    StepWriter writer;
    const int root = writer.assembly("scene");
    for (usize i = 0; i < boxes.size(); ++i) {
        const int shape =
            writer.boxes({{boxes[i].lo, boxes[i].hi, boxes[i].cavity, "box", boxes[i].splitTop}});
        writer.place(root, writer.part("box" + std::to_string(i), shape), shape, {0, 0, 0});
    }
    const std::string text = writer.text();
    char path[] = "/tmp/geocutXXXXXX";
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

/// A big box, and a small one wholly below a cut at z = 2 that reaches a unit into it, so rays
/// through the big one's cut pass in and out of the small one before leaving the big one.
inline std::vector<CutBox> reachingBoxes() {
    return {{{0, 0, 0}, {4, 4, 4}}, {{3, 1, 1}, {6, 3, 1.5}}};
}

/// A small box resting on a wide one: the small one's bottom lies flat on the wide one's top.
inline std::vector<CutBox> restingBoxes() {
    return {{{0, 0, 0}, {6, 6, 2}}, {{1.5, 1.5, 2}, {4.5, 4.5, 4}}};
}

/// Boards in one place, each reaching into the next, their tops and sides in one plane; another end
/// to end with the last; and a thin label on it.
inline std::vector<CutBox> flushBoxes() {
    return {{{0, 0, 0}, {110, 60, 8}},
            {{32, 0, 0}, {143, 60, 8}},
            {{63, 0, 0}, {180, 60, 8}},
            {{180, 0, 0}, {215, 60, 8}},
            {{150, 18, 8}, {172, 42, 8.2}}};
}

/// Parts that hold the same points, as a cut along their middle shows them: on a base plate, three
/// options for a bracket in one place; a pin pressed into a collar too small for it, beside a
/// spacer; and a casting with two results drawn in it, one flush with its top, let into the plate.
inline std::vector<CutBox> overlappingBoxes() {
    return {{{0, 0, 0}, {260, 70, 10}},     {{10, 14, 10}, {60, 56, 26}},
            {{26, 10, 10}, {76, 60, 22}},   {{44, 14, 10}, {96, 56, 30}},
            {{112, 10, 10}, {128, 60, 50}}, {{104, 24, 22}, {158, 46, 40}},
            {{128, 16, 10}, {136, 54, 46}}, {{170, 8, 4}, {250, 62, 44}},
            {{182, 14, 26}, {216, 56, 44}}, {{200, 20, 12}, {238, 50, 32}}};
}

/// A flat box whose top is two faces meeting smoothly along its middle.
inline std::vector<CutBox> splitTopBox() {
    return {{{0, 0, 0}, {4, 4, 2}, false, true}};
}

} // namespace geo::test
