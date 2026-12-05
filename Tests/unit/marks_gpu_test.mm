// Marks drawn in Metal (annotate.metal): a line through a box is solid where it is seen and in its
// hidden pattern, fainter, exactly where the box hides it; only where it is seen does it take
// clicks; and a section cuts it as it cuts the model. webgpu_test.mm checks Dawn against these.

#if defined(GEO_TEST_WORKER_PATH)

#include "core/offscreen_view.h"
#include "cut_fixture.h"
#include "engine.h"
#include "gpu/renderer.h"
#include "shaders/shared/gpu_types.h"

#import <Foundation/Foundation.h>

#include <algorithm>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

using namespace geo;

namespace {

constexpr int kWidth = 400, kHeight = 200;

// A box 20 across, seen from the front at 0.2 mm a pixel, so it covers columns 150 to 250; and a
// layer with a line through its middle, from 20 before it to 20 after, across columns 50 to 350
// along the middle row.
struct LineThroughBox {
    std::unique_ptr<gpu::Renderer> renderer =
        gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
    engine::OffscreenView frame;
    std::string layer = R"({"schema": "geometryview.annotations/1", "id": "m", "title": "M",
        "items": [{"id": "line", "title": "Line", "tone": "critical", "shapes": [
          {"kind": "polyline", "points": [[-20, 10, 10], [40, 10, 10]]}]}]})";

    explicit LineThroughBox(const std::vector<GeoPlane>& planes = {}) {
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
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        options.section_planes = planes.data();
        options.section_plane_count = u32(planes.size());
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

    // How red each column is along the middle rows, at its reddest: red less the mean of green
    // and blue, so the white sheet and the black ink are both 0.
    std::vector<int> redness() {
        const std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
        REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
        std::vector<int> red(kWidth, 0);
        for (int y = kHeight / 2 - 4; y <= kHeight / 2 + 4; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const usize i = (usize(y) * kWidth + usize(x)) * 4;
                red[x] = std::max(red[x], int(bgra[i + 2]) - (int(bgra[i]) + int(bgra[i + 1])) / 2);
            }
        }
        return red;
    }
};

} // namespace

TEST_CASE("a line through a box is solid where seen, and dashed and faint exactly where hidden") {
    @autoreleasepool {
        LineThroughBox scene;
        const std::vector<int> red = scene.redness();
        // Seen: every column, before the box and after it.
        int seen = 255;
        for (int x = 55; x < 345; ++x) {
            if (x <= 146 || x >= 254) {
                CAPTURE(x);
                CHECK(red[x] > 100);
                seen = std::min(seen, red[x]);
            }
        }
        // Hidden: never as strong as seen; in dashes, five points on and three off.
        usize on = 0, gaps = 0;
        bool was = true;
        for (int x = 154; x <= 246; ++x) {
            CAPTURE(x);
            CHECK(red[x] < seen * 3 / 4);
            const bool lit = red[x] > seen / 5;
            on += lit ? 1 : 0;
            gaps += was && !lit ? 1 : 0;
            was = lit;
        }
        const double share = double(on) / 93.0;
        CAPTURE(share);
        CHECK(share > 0.45);
        CHECK(share < 0.8);
        CHECK(gaps >= 4); // 93 pixels, at 16 a period
        // Past its ends, nothing.
        for (const int x : {20, 40, 360, 380}) {
            CHECK(red[x] < 10);
        }
    }
}

TEST_CASE("a mark takes clicks where it is seen, and the model where it is hidden") {
    @autoreleasepool {
        LineThroughBox scene;
        (void)scene.redness();
        const auto idAt = [&](int x, int y) -> u32 {
            const auto hit = scene.renderer->readPixel(x, y, scene.frame.view.depth);
            return hit ? hit->id : 0;
        };
        const int y = kHeight / 2;
        CHECK(idAt(100, y) == kMarkIdBase + 0);
        CHECK(idAt(300, y) == kMarkIdBase + 0);
        const u32 box = idAt(200, y);
        CHECK(box != 0);
        CHECK(box < kMarkIdBase);
        CHECK(idAt(100, y - 20) == 0); // the sheet beside it
    }
}

TEST_CASE("a section cuts marks as it cuts the model") {
    @autoreleasepool {
        // Everything past x = 30 cut away: the line's last 10 mm, columns 300 to 350.
        LineThroughBox scene({{{30.0, 0.0, 0.0}, {1.0, 0.0, 0.0}}});
        const std::vector<int> red = scene.redness();
        CHECK(red[100] > 100);
        CHECK(red[280] > 100);
        for (int x = 305; x < 350; ++x) {
            CAPTURE(x);
            CHECK(red[x] < 10);
        }
    }
}

#endif
