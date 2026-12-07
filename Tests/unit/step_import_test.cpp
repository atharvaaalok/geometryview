// Runs whole STEP imports through the real OCCT worker. Skipped when the worker is not built.
#include "format/blob.h"
#include "step/step_import.h"
#include "step_fixture.h"
#include "tangent_fixture.h"

#include <cmath>
#include <cstdlib>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unistd.h>
#include <vector>

using namespace geo;
namespace fs = std::filesystem;

#ifdef GEO_TEST_WORKER_PATH

namespace {

struct Totals {
    usize definitions = 0, occurrences = 0, triangles = 0;
    double area = 0.0, volume = 0.0;
};

// Imports `text` and totals the world-space surface the cache file describes.
bool importText(const std::string& text, const std::string& worker, Totals& totals,
                import::StepStats& stats, std::string& error) {
    char path[] = "/tmp/geostepXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::StepOptions options;
    options.workerPath = worker;
    const bool ok = import::importStep({reinterpret_cast<const u8*>(text.data()), text.size()}, fd,
                                       nullptr, options, stats, error);
    std::vector<u8> bytes(usize(lseek(fd, 0, SEEK_END)));
    pread(fd, bytes.data(), bytes.size(), 0);
    close(fd);
    unlink(path);
    if (!ok) {
        return false;
    }

    std::span<const format::SegmentEntry> segments;
    REQUIRE(format::parseHeader(bytes, segments, error));
    std::vector<format::SegmentView> views(segments.size());
    const format::SegmentView* model = nullptr;
    for (usize i = 0; i < segments.size(); ++i) {
        REQUIRE(format::parseSegment(
            std::span<const u8>(bytes).subspan(segments[i].offset, segments[i].size), views[i],
            error));
        if (views[i].hasModel()) {
            model = &views[i];
        }
    }
    REQUIRE(model != nullptr);
    totals.definitions = model->definitionInfos.size();
    totals.occurrences = model->occurrences.size();
    for (const format::SegmentView& view : views) {
        for (const format::DefinitionRecord& d : view.definitions) {
            u32 placements = 0;
            for (const format::OccurrenceRecord& o : model->occurrences) {
                placements += o.definition == d.definition;
            }
            const auto position = [&](u32 vertex) {
                const PackedVertex& v = view.vertices[d.firstVertex + vertex];
                std::array<u32, 3> grid = {v.x, v.y, v.z};
                if ((d.flags & kDefinitionWide) != 0) {
                    const u32 high = view.highBits[d.firstHighBits + vertex];
                    for (int axis = 0; axis < 3; ++axis) {
                        grid[axis] |= ((high >> (8 * axis)) & 0xFF) << 16;
                    }
                }
                std::array<double, 3> p{};
                for (int axis = 0; axis < 3; ++axis) {
                    p[axis] = double(grid[axis]) * d.decodeScale[axis] + d.boundsMin[axis];
                }
                return p;
            };
            for (u32 m = 0; m < d.meshletCount; ++m) {
                const Meshlet& meshlet = view.meshlets[d.firstMeshlet + m];
                for (u32 t = 0; t < meshlet.triangleCount; ++t) {
                    const u32 packed = view.triangles[d.firstTriangle + meshlet.triangleOffset + t];
                    const auto a = position(meshlet.vertexOffset + (packed & 0xFF));
                    const auto b = position(meshlet.vertexOffset + ((packed >> 8) & 0xFF));
                    const auto c = position(meshlet.vertexOffset + ((packed >> 16) & 0xFF));
                    const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
                    const double w[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                    const double n[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2],
                                         u[0] * w[1] - u[1] * w[0]};
                    totals.area +=
                        placements * 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    totals.volume += placements * (a[0] * n[0] + a[1] * n[1] + a[2] * n[2]) / 6.0;
                    totals.triangles += placements;
                }
            }
        }
    }
    return true;
}

} // namespace

TEST_CASE("an assembly imports through OCCT workers with shared definitions") {
    test::StepWriter writer;
    const int root = writer.assembly("rig");
    const int a = writer.box({0, 0, 0}, {1, 2, 3});
    const int b = writer.box({0, 0, 0}, {1, 2, 3});
    writer.place(root, writer.part("left", a), a, {10, 0, 0});
    writer.place(root, writer.part("right", b), b, {20, 0, 0});

    Totals totals;
    import::StepStats stats;
    std::string error;
    REQUIRE_MESSAGE(importText(writer.text(), GEO_TEST_WORKER_PATH, totals, stats, error), error);
    CHECK(stats.failedFaces == 0);
    CHECK(totals.definitions == 1);
    CHECK(totals.occurrences == 2);
    CHECK(totals.triangles == 24);
    CHECK(totals.area == doctest::Approx(2 * 22.0).epsilon(1e-4));
    CHECK(totals.volume == doctest::Approx(2 * 6.0).epsilon(1e-4));
}

TEST_CASE("a cavity is subtracted") {
    test::StepWriter writer;
    writer.part("hollow", writer.box({0, 0, 0}, {4, 4, 4}, true));
    Totals totals;
    import::StepStats stats;
    std::string error;
    REQUIRE_MESSAGE(importText(writer.text(), GEO_TEST_WORKER_PATH, totals, stats, error), error);
    CHECK(totals.volume == doctest::Approx(64.0 - 8.0).epsilon(1e-4));
}

// A body meshed a face at a time meets itself along every edge, as one meshed whole does: the
// shared edges are meshed alike on both sides, so a tangent edge never falls apart into two open
// rims, which would be inked as creases (ADR 0009).
TEST_CASE("a body meshed in slices has the same edges as one meshed whole") {
    const auto edgesOf = [](const std::string& blob) {
        std::ifstream in(blob, std::ios::binary);
        const std::vector<u8> bytes{std::istreambuf_iterator<char>(in), {}};
        std::span<const format::SegmentEntry> segments;
        std::string error;
        REQUIRE_MESSAGE(format::parseHeader(bytes, segments, error), error);
        std::array<usize, 3> classes{};
        bool surfaces = false;
        for (const format::SegmentEntry& entry : segments) {
            format::SegmentView view;
            REQUIRE_MESSAGE(
                format::parseSegment(std::span<const u8>(bytes).subspan(entry.offset, entry.size),
                                     view, error),
                error);
            surfaces = surfaces || (view.hasModel() && view.facesAreSurfaces());
            for (const EdgeSegment& segment : view.edgeSegments) {
                ++classes[std::min<u32>(segment.faceB >> kEdgeClassShift, 2)];
            }
        }
        CHECK(surfaces);
        return classes;
    };
    import::StepStats wholeStats, slicedStats;
    const std::string whole = test::importTangentBlock(GEO_TEST_WORKER_PATH, 0, &wholeStats);
    const std::string sliced = test::importTangentBlock(GEO_TEST_WORKER_PATH, 1, &slicedStats);
    CHECK(wholeStats.chunks == 2);                  // a chunk for each body, read whole
    CHECK(slicedStats.chunks == slicedStats.faces); // a chunk for each face
    const std::array<usize, 3> a = edgesOf(whole), b = edgesOf(sliced);
    unlink(whole.c_str());
    unlink(sliced.c_str());
    CHECK(a[kEdgeSmooth] > 100); // every fillet's two borders
    CHECK(a[kEdgeCrease] > 0);   // the block's bottom border
    CHECK(a[kEdgeBoundary] == 0);
    CHECK(b[kEdgeBoundary] == 0);
    CHECK(b[kEdgeSmooth] == a[kEdgeSmooth]);
    CHECK(b[kEdgeCrease] == a[kEdgeCrease]);
}

// Each face's surface, as the file gives it, kept in the model for the geometry queries (ADR 0023,
// X10): the block's top and sides, its rounded edges and corners, and the ring's.
TEST_CASE("a STEP model keeps each face's kind of surface") {
    const std::string path = test::importTangentBlock(GEO_TEST_WORKER_PATH);
    std::ifstream file(path, std::ios::binary);
    const std::vector<u8> bytes((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
    unlink(path.c_str());
    std::span<const format::SegmentEntry> segments;
    std::string error;
    REQUIRE(format::parseHeader(bytes, segments, error));
    std::array<usize, 11> counts{};
    usize faces = 0;
    for (const format::SegmentEntry& entry : segments) {
        format::SegmentView view;
        REQUIRE_MESSAGE(
            format::parseSegment(std::span<const u8>(bytes).subspan(entry.offset, entry.size), view,
                                 error),
            error);
        if (!view.hasModel()) {
            continue;
        }
        for (const format::DefinitionInfo& info : view.definitionInfos) {
            faces += info.faceCount;
        }
        for (const u8 kind : view.faceKinds) {
            REQUIRE(kind < counts.size());
            ++counts[kind];
        }
    }
    using format::SurfaceKind;
    CHECK(faces == 26);
    CHECK(counts[usize(SurfaceKind::Plane)] == 8);
    CHECK(counts[usize(SurfaceKind::Cylinder)] == 10);
    CHECK(counts[usize(SurfaceKind::Torus)] == 4);
    CHECK(counts[usize(SurfaceKind::Revolution)] == 4);
    CHECK(counts[usize(SurfaceKind::Unknown)] == 0);
    CHECK(format::surfaceKindName(u8(SurfaceKind::BSpline)) == "bspline");
    CHECK(format::surfaceKindName(200).empty());
}

TEST_CASE("a crashing worker fails the import without taking the caller down") {
    const fs::path crasher = fs::temp_directory_path() / "geo-crashing-worker.sh";
    std::ofstream(crasher) << "#!/bin/sh\nkill -SEGV $$\n";
    fs::permissions(crasher, fs::perms::owner_all);
    test::StepWriter writer;
    writer.part("box", writer.box({0, 0, 0}, {1, 1, 1}));

    Totals totals;
    import::StepStats stats;
    std::string error;
    CHECK_FALSE(importText(writer.text(), crasher.string(), totals, stats, error));
    CHECK(stats.crashedWorkers > 0);
    CHECK_FALSE(error.empty());
    fs::remove(crasher);
}

#endif
