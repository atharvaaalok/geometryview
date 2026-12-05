// Labels drawn in Metal (labels.metal): the atlas built into the engine reads as the PNG stores it,
// and glyphs are drawn over the finished frame in their ink, ringed by their halo, the model
// never covering them. webgpu_test.mm checks Dawn against Metal.

#if defined(GEO_TEST_WORKER_PATH)

#include "core/offscreen_view.h"
#include "cut_fixture.h"
#include "engine.h"
#include "gpu/label_atlas.h"
#include "gpu/renderer.h"
#include "render/labels.h"
#include "scene/segment.h"
#include "shaders/shared/gpu_types.h"

#import <Foundation/Foundation.h>

#include <doctest/doctest.h>
#include <fcntl.h>
#include <unistd.h>

#include <memory>
#include <numeric>
#include <string>
#include <vector>

using namespace geo;

TEST_CASE("the labels' atlas built into the engine reads as label_atlas.png stores it") {
    std::vector<u8> pixels;
    REQUIRE(gpu::decodeLabelAtlas(pixels));
    REQUIRE(pixels.size() == usize(render::kLabelAtlasWidth) * render::kLabelAtlasHeight);
    // The sum of its bytes as Python's imaging library reads them: nothing colour managed.
    CHECK(std::accumulate(pixels.begin(), pixels.end(), u64(0)) == 24061297u);
    // The space's cell is all outside a glyph; H's stems are inside.
    const auto texel = [&](u32 cell, u32 x, u32 y) {
        const u32 column = cell % render::kLabelAtlasColumns,
                  row = cell / render::kLabelAtlasColumns;
        return pixels[usize(row * render::kLabelCellHeight + y) * render::kLabelAtlasWidth +
                      column * render::kLabelCellWidth + x];
    };
    u8 space = 0;
    for (u32 y = 0; y < render::kLabelCellHeight; ++y) {
        for (u32 x = 0; x < render::kLabelCellWidth; ++x) {
            space = std::max(space, texel(0, x, y));
        }
    }
    CHECK(space == 0);
    CHECK(texel(*render::labelCell('H'), 8, 26) == 166);
}

namespace {

constexpr int kWidth = 400, kHeight = 200;

// A box 20 across, seen from the front at 0.2 mm a pixel, covering columns 150 to 250 and rows 50
// to 150, in Technical, on its white sheet.
struct Box {
    std::unique_ptr<gpu::Renderer> renderer =
        gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
    engine::OffscreenView frame;

    Box() {
        REQUIRE(renderer != nullptr);
        const std::string blob =
            test::importBoxes({{{0, 0, 0}, {20, 20, 20}}}, GEO_TEST_WORKER_PATH);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.azimuth_degrees = 0;
        options.elevation_degrees = 0;
        options.world_per_pixel = 0.2;
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        unlink(blob.c_str());
        REQUIRE_MESSAGE(engine::prepareOffscreen(*renderer, segments, options, frame, error),
                        error);
    }

    std::vector<u8> draw() {
        std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
        REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
        return bgra;
    }
};

struct Rgb {
    int r, g, b;
};

Rgb at(const std::vector<u8>& bgra, int x, int y) {
    const usize i = (usize(y) * kWidth + usize(x)) * 4;
    return {bgra[i + 2], bgra[i + 1], bgra[i]};
}

bool near(Rgb a, Rgb b, int within = 24) {
    return std::abs(a.r - b.r) <= within && std::abs(a.g - b.g) <= within &&
           std::abs(a.b - b.b) <= within;
}

} // namespace

TEST_CASE("labels are drawn over the frame, in their ink, ringed by their halo") {
    @autoreleasepool {
        Box box;
        const std::vector<u8> bare = box.draw();

        // "HH", 64 pixels to the em, the baseline at row 120, its pen from column 160: over the
        // box. H's stems are a tenth of an em in from each side of its advance.
        std::vector<LabelGlyph> glyphs;
        const u32 red = render::packColor(1, 0, 0), blue = render::packColor(0, 0, 1);
        CHECK(render::setLabelText(render::codePoints("HH"), {160, 120}, 64, red, blue, glyphs) ==
              0);
        box.renderer->syncLabels(glyphs);
        const std::vector<u8> drawn = box.draw();

        // Each H's left stem, halfway up, is ink; just outside it, halo; well clear of the first,
        // the box.
        const float advance = 0.6f * 64;
        for (int k = 0; k < 2; ++k) {
            CAPTURE(k);
            int stem = -1;
            for (int x = 160 + int(float(k) * advance); x < 160 + int((float(k) + 0.5f) * advance);
                 ++x) {
                if (near(at(drawn, x, 100), {255, 0, 0}, 8)) {
                    stem = x;
                    break;
                }
            }
            REQUIRE(stem > 0);
            CHECK(near(at(drawn, stem - 3, 100), {0, 0, 255}, 60));
            if (k == 0) { // left of the second is the first's right stem
                CHECK(near(at(drawn, stem - 12, 100), at(bare, stem - 12, 100), 4));
            }
        }
        // Between the two, the second's halo has not covered the first's right stem.
        const int right = 160 + int(advance) - 8;
        bool inked = false;
        for (int x = right - 6; x <= right + 2; ++x) {
            inked = inked || near(at(drawn, x, 100), {255, 0, 0}, 8);
        }
        CHECK(inked);
        // Nothing far from the text changed.
        CHECK(near(at(drawn, 20, 20), at(bare, 20, 20), 0));
        CHECK(near(at(drawn, 300, 100), at(bare, 300, 100), 0));

        // Taken away, the frame is as it was.
        box.renderer->syncLabels({});
        const std::vector<u8> again = box.draw();
        CHECK(again == bare);
    }
}

TEST_CASE("a picture of a layer's dimensions draws their values") {
    @autoreleasepool {
        Box box;
        const std::vector<u8> bare = box.draw();
        // A dimension along the box's foot, in the critical tone: its value above it, on the box.
        const std::string layer = R"({"schema": "geometryview.annotations/1", "id": "d",
            "title": "D", "items": [{"id": "w", "title": "W", "tone": "critical", "shapes": [
              {"kind": "dimension", "from": [0, 0, 2], "to": [20, 0, 2], "text": "20"}]}]})";
        const std::string blob =
            test::importBoxes({{{0, 0, 0}, {20, 20, 20}}}, GEO_TEST_WORKER_PATH);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.azimuth_degrees = 0;
        options.elevation_degrees = 0;
        options.world_per_pixel = 0.2;
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        unlink(blob.c_str());
        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(*box.renderer, segments, options, frame, error),
                        error);
        const std::vector<u8> drawn = box.renderer->renderOffscreen(frame.view);
        // Red pixels, centred over the line's middle (column 200), above its row (140).
        usize count = 0;
        double sumX = 0, sumY = 0;
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const Rgb c = at(drawn, x, y);
                if (c.r - (c.g + c.b) / 2 > 100 && y < 138) {
                    ++count;
                    sumX += x;
                    sumY += y;
                }
            }
        }
        CAPTURE(count);
        REQUIRE(count > 20);
        CHECK(sumX / double(count) == doctest::Approx(200.0).epsilon(0.02));
        CHECK(sumY / double(count) < 136.0);
        CHECK(sumY / double(count) > 110.0);
    }
}

#endif
