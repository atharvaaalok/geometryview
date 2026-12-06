// Tangent edges, where two of a part's surfaces meet smoothly: drawn thinner and lighter than
// creases, on STEP models only (ADR 0009).
//
// Tests/data/tangent_block.step, written by Tools/make_tangent_fixture.py with build123d: a block
// 60 along X, 40 across and 20 tall, its top at z = 0, its vertical edges rounded R8 and its top
// border R5, so every edge of its top is tangent and its bottom border a crease; and beside it, at
// x = 90, a ring 80 across outside, 60 inside and 18 tall, its four circular edges rounded R1.5.
#pragma once

#include "core/offscreen_view.h"
#include "engine.h"
#include "nav/camera.h"
#include "render/backend.h"
#include "render/view.h"
#include "scene/scene.h"
#include "step/step_import.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>
#include <vector>

namespace geo::test {

/// Imports the fixture, its bodies meshed whole, or a slice per `chunkBytes` of their text: 1
/// meshes each face alone, as a large file's bodies are meshed in slices.
inline std::string importTangentBlock(const char* workerPath, usize chunkBytes = 0,
                                      import::StepStats* statsOut = nullptr) {
    std::ifstream file(GEO_TEST_DATA_DIR "/tangent_block.step", std::ios::binary);
    REQUIRE(file);
    const std::string text((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    char path[] = "/tmp/geotangentXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::StepOptions options;
    options.workerPath = workerPath;
    options.chunkBytes = chunkBytes;
    import::StepStats stats;
    std::string error;
    const bool ok = import::importStep({reinterpret_cast<const u8*>(text.data()), text.size()}, fd,
                                       nullptr, options, stats, error);
    close(fd);
    REQUIRE_MESSAGE(ok, error);
    if (statsOut != nullptr) {
        *statsOut = std::move(stats);
    }
    return path;
}

/// The block's front, from in front and above, in ortho: what its three front lines are drawn as.
struct TangentView {
    static constexpr u32 kWidth = 640, kHeight = 400;
    engine::OffscreenView frame;
    nav::Camera camera;
    nav::Viewport viewport{double(kWidth), double(kHeight)};

    /// Options for drawing it in `style`, with nothing that moves a line or shades the sheet.
    static GeoRenderOptions options(GeoStyle style) {
        GeoRenderOptions o = geo_default_render_options();
        o.width = kWidth;
        o.height = kHeight;
        o.overlay = false;
        o.look.style = style;
        o.look.cast_shadow = false;
        o.look.grain = 0.0f;
        o.look.wobble = 0.0f;
        return o;
    }

    TangentView(render::Backend& backend, const std::string& blob, GeoStyle style) {
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        REQUIRE_MESSAGE(engine::prepareOffscreen(backend, segments, options(style), frame, error),
                        error);
        const Aabb block{simd_make_double3(-30, -20, -20), simd_make_double3(30, 20, 0)};
        const double e = 35.0 * M_PI / 180.0;
        const Vec3 direction = simd_make_double3(0.0, -std::cos(e), std::sin(e));
        camera.perspective = false;
        camera.lookAt(block.center() + direction, block.center(), simd_make_double3(0, 0, 1));
        nav::fit(camera, block, viewport, 1.15);
        frame.view = render::makeView(camera, viewport, frame.scene.bounds().value());
    }

    /// Where a point of the model is drawn, in pixels.
    std::array<int, 2> pixelOf(Vec3 p) const {
        const nav::NdcPoint ndc = camera.project(p, viewport);
        return {int((ndc.x + 1.0) * 0.5 * kWidth), int((1.0 - ndc.y) * 0.5 * kHeight)};
    }

    /// The share of a line along the block's front, at `y` and `z` from x = -20 to 20, drawn
    /// darker than `below` by a pixel within one of it, of 200 samples.
    double darker(const std::vector<u8>& bgra, double y, double z, int below) const {
        int count = 0;
        constexpr int kSamples = 200;
        for (int i = 0; i < kSamples; ++i) {
            const auto [x, row] =
                pixelOf(simd_make_double3(-20.0 + 40.0 * i / (kSamples - 1), y, z));
            int least = 255;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const usize at = (usize(row + dy) * kWidth + usize(x + dx)) * 4;
                    least = std::min({least, int(bgra[at]), int(bgra[at + 1]), int(bgra[at + 2])});
                }
            }
            count += least < below ? 1 : 0;
        }
        return double(count) / kSamples;
    }
};

// The block's three lines along its front: where its top meets the top fillet, where that fillet
// meets the front, both tangent, and its bottom border, a crease.
inline constexpr double kTopTangent[2] = {-15.0, 0.0};
inline constexpr double kFrontTangent[2] = {-20.0, -5.0};
inline constexpr double kBottomCrease[2] = {-20.0, -20.0};
// A point on the top fillet's front, halfway round it.
inline Vec3 frontFillet() {
    return simd_make_double3(0.0, -18.54, -1.46);
}

} // namespace geo::test
