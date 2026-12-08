// Marks drawn in Metal (annotate.metal): a line through a box is solid where it is seen and in its
// hidden pattern, fainter, exactly where the box hides it; only where it is seen does it take
// clicks; and a section cuts it as it cuts the model. webgpu_test.mm checks Dawn against these.

#if defined(GEO_TEST_WORKER_PATH)

#include "core/offscreen_view.h"
#include "cut_fixture.h"
#include "engine.h"
#include "gpu/renderer.h"
#include "import.h"
#include "shaders/shared/gpu_types.h"

#import <Foundation/Foundation.h>

#include <algorithm>
#include <cstdio>
#include <doctest/doctest.h>
#include <fcntl.h>
#include <format>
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

    std::string drawings; // with them, drawn in place of the layer

    explicit LineThroughBox(const std::vector<GeoPlane>& planes = {}, std::string drawn = {})
        : drawings(std::move(drawn)) {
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
        if (drawings.empty()) {
            options.annotations = layer.data();
            options.annotations_length = layer.size();
        } else {
            options.drawings = drawings.data();
            options.drawings_length = drawings.size();
        }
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

    // How red each column is along rows `y` - 4 to `y` + 4, at its reddest: red less the mean of
    // green and blue, so the white sheet and the black ink are both 0.
    std::vector<int> redness(int middle = kHeight / 2) {
        const std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
        REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
        std::vector<int> red(kWidth, 0);
        for (int y = middle - 4; y <= middle + 4; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const usize i = (usize(y) * kWidth + usize(x)) * 4;
                red[x] = std::max(red[x], int(bgra[i + 2]) - (int(bgra[i]) + int(bgra[i + 1])) / 2);
            }
        }
        return red;
    }

    // The rows of column `x` that are plainly red.
    int redRows(int x) {
        const std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
        REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
        int rows = 0;
        for (int y = 0; y < kHeight; ++y) {
            const usize i = (usize(y) * kWidth + usize(x)) * 4;
            rows += int(bgra[i + 2]) - (int(bgra[i]) + int(bgra[i + 1])) / 2 > 100 ? 1 : 0;
        }
        return rows;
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

// A drawing's line through the box, red, its look as given (ADR 0023, "Drawing").
std::string drawnLine(const char* look) {
    return std::format(R"([{{"id": "d", "items": [{{"kind": "line",
        "points": [[-20, 10, 10], [40, 10, 10]], "colour": "#ff0000", {}}}]}}])",
                       look);
}

TEST_CASE("a drawing's line is drawn in its own colour, width, pattern and hidden look") {
    @autoreleasepool {
        // Hidden: left out where the box hides it; drawn over it as where seen.
        std::vector<int> red = LineThroughBox({}, drawnLine(R"("hidden": "hide")")).redness();
        CHECK(red[100] > 200);
        CHECK(red[300] > 200);
        for (int x = 154; x <= 246; ++x) {
            CAPTURE(x);
            CHECK(red[x] < 10);
        }
        red = LineThroughBox({}, drawnLine(R"("hidden": "over")")).redness();
        for (int x = 154; x <= 246; ++x) {
            CAPTURE(x);
            CHECK(red[x] > 200);
        }
        // Faint: solid where hidden, a third as strong.
        red = LineThroughBox({}, drawnLine(R"("hidden": "faint")")).redness();
        for (int x = 160; x <= 240; ++x) {
            CAPTURE(x);
            CHECK(red[x] > 30);
            CHECK(red[x] < 150);
        }

        // Its own dashes, 10 points on and 10 off at 2 pixels a point: 40 pixels a period.
        red = LineThroughBox({}, drawnLine(R"("pattern": [10], "hidden": "over")")).redness();
        int on = 0, gaps = 0;
        bool was = true;
        for (int x = 55; x <= 345; ++x) {
            const bool lit = red[x] > 100;
            on += lit ? 1 : 0;
            gaps += was && !lit ? 1 : 0;
            was = lit;
        }
        const double share = double(on) / 291.0;
        CAPTURE(share);
        CHECK(share > 0.4);
        CHECK(share < 0.6);
        CHECK(gaps >= 6);
        CHECK(gaps <= 8);

        // Its width, in points: 6 of them, 12 pixels, against the style's, about 1.
        const int thin = LineThroughBox({}, drawnLine(R"("hidden": "hide")")).redRows(100);
        const int wide = LineThroughBox({}, drawnLine(R"("width": 6)")).redRows(100);
        CAPTURE(thin);
        CAPTURE(wide);
        CHECK(thin <= 4);
        CHECK(wide >= 11);
        CHECK(wide <= 14);
    }
}

TEST_CASE("a drawing on the view is where it was put, over the model, whatever the camera") {
    @autoreleasepool {
        // From 10 to 190 points across, 50 down: pixels 20 to 380, row 100, over the box.
        LineThroughBox scene({}, R"([{"id": "v", "items": [{"kind": "line", "anchor": "view",
            "points": [[10, 50], [190, 50]], "colour": "#ff0000", "width": 2}]}])");
        const std::vector<int> red = scene.redness();
        for (int x = 24; x <= 376; ++x) {
            CAPTURE(x);
            CHECK(red[x] > 200);
        }
        CHECK(red[10] < 10);
        CHECK(red[390] < 10);
        // It takes clicks, over the box as beside it.
        for (const int x : {100, 200}) {
            const auto hit = scene.renderer->readPixel(x, kHeight / 2, scene.frame.view.depth);
            REQUIRE(hit.has_value());
            CHECK(hit->id == kMarkIdBase + 0);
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

namespace {

// Packs a picture's meshes in this process, as gcli does.
int packHere(const uint8_t* request, size_t size, void*) {
    std::FILE* file = std::tmpfile();
    const int fd = file != nullptr ? dup(fileno(file)) : -1;
    if (file != nullptr) {
        std::fclose(file);
    }
    import::ImportResult result;
    std::string error;
    if (fd >= 0 && !import::importMesh({request, size}, fd, nullptr, result, error)) {
        close(fd);
        return -1;
    }
    return fd;
}

} // namespace

TEST_CASE("a mesh before a box is drawn in its tone, takes clicks, and is no part to see through") {
    @autoreleasepool {
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        // A block 6 wide in front of the box, columns 160 to 190 and rows 90 to 110.
        const std::string layer = R"({"schema": "geometryview.annotations/1", "id": "m",
            "title": "M", "items": [{"id": "block", "title": "Block", "tone": "critical",
              "shapes": [{"kind": "mesh",
               "positions": [2, -10, 8, 8, -10, 8, 2, -4, 8, 8, -4, 8,
                             2, -10, 12, 8, -10, 12, 2, -4, 12, 8, -4, 12],
               "triangles": [0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4,
                             2, 6, 7, 2, 7, 3, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5]}]}]})";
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
        options.pack_meshes = packHere;
        const std::string blob =
            test::importBoxes({{{0, 0, 0}, {20, 20, 20}}}, GEO_TEST_WORKER_PATH);
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        unlink(blob.c_str());
        engine::OffscreenView frame;
        REQUIRE_MESSAGE(engine::prepareOffscreen(*renderer, segments, options, frame, error),
                        error);
        CHECK(frame.annotationReport.find(R"("unsupported":0)") != std::string::npos);

        // In its tone, over the box's white: red less the mean of green and blue.
        const std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
        REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
        const auto redness = [&](int x, int y) {
            const usize i = (usize(y) * kWidth + usize(x)) * 4;
            return int(bgra[i + 2]) - (int(bgra[i]) + int(bgra[i + 1])) / 2;
        };
        CHECK(redness(175, kHeight / 2) > 60);
        CHECK(redness(220, kHeight / 2) < 10);
        // Its ids follow the box's six: picked, it is the mesh, not the box behind it.
        const auto idAt = [&](int x, int y) -> u32 {
            const auto hit = renderer->readPixel(x, y, frame.view.depth);
            return hit ? hit->id : 0;
        };
        const u32 box = idAt(220, kHeight / 2);
        const u32 mesh = idAt(175, kHeight / 2);
        CHECK(box >= 1);
        CHECK(box <= 6);
        CHECK(mesh > 6);
        CHECK(mesh < kMarkIdBase);
        // See-through's views see through it to the box, occurrence 1; the mesh, 2, is never seen.
        const render::OccurrenceIds ids = renderer->renderOccurrenceIds(frame.view, 64);
        CHECK(std::count(ids.front.begin(), ids.front.end(), 2u) == 0);
        CHECK(std::count(ids.behind.begin(), ids.behind.end(), 2u) == 0);
        CHECK(std::count(ids.front.begin(), ids.front.end(), 1u) > 0);
    }
}

TEST_CASE("a mesh drawn into a part has its cap where a section cuts both, over the part's") {
    // Brief 08 of the geometry linter: a finding's region drawn into the part it is about, cut by
    // a section, lost its cap, since the mesh and the part were counted as one. Here a block inside
    // the box, columns 180 to 220 and rows 80 to 120, and the near half of both cut away at y = 10.
    // Then the same with the block reaching out through the box's back, so that its far side lies
    // behind the box's.
    @autoreleasepool {
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        const std::string blob =
            test::importBoxes({{{0, 0, 0}, {20, 20, 20}}}, GEO_TEST_WORKER_PATH);
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        unlink(blob.c_str());
        for (const double back : {16.0, 30.0}) {
            CAPTURE(back);
            const std::string layer = std::format(
                R"({{"schema": "geometryview.annotations/1", "id": "m", "title": "M",
                "items": [{{"id": "block", "title": "Block", "tone": "critical",
                  "shapes": [{{"kind": "mesh",
                   "positions": [6, 4, 6, 14, 4, 6, 6, {0}, 6, 14, {0}, 6,
                                 6, 4, 14, 14, 4, 14, 6, {0}, 14, 14, {0}, 14],
                   "triangles": [0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4,
                                 2, 6, 7, 2, 7, 3, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5]}}]}}]}})",
                back);
            const std::vector<GeoPlane> cut = {{{0.0, 10.0, 0.0}, {0.0, -1.0, 0.0}}};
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
            options.pack_meshes = packHere;
            options.section_planes = cut.data();
            options.section_plane_count = u32(cut.size());
            engine::OffscreenView frame;
            REQUIRE_MESSAGE(engine::prepareOffscreen(*renderer, segments, options, frame, error),
                            error);
            const std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
            REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
            // The most red over a few pixels round a point, against the hatching's ink.
            const auto redness = [&](int cx, int cy) {
                int most = -255;
                for (int y = cy - 3; y <= cy + 3; ++y) {
                    for (int x = cx - 3; x <= cx + 3; ++x) {
                        const usize i = (usize(y) * kWidth + usize(x)) * 4;
                        most = std::max(most,
                                        int(bgra[i + 2]) - (int(bgra[i]) + int(bgra[i + 1])) / 2);
                    }
                }
                return most;
            };
            CHECK(redness(200, kHeight / 2) > 60); // the block's cap
            CHECK(redness(190, 90) > 60);
            CHECK(redness(165, kHeight / 2) < 10); // the box's, round it
            CHECK(redness(235, 70) < 10);
            // Picked there, the cap is the block's.
            const auto hit = renderer->readPixel(200, kHeight / 2, frame.view.depth);
            REQUIRE(hit);
            CHECK(hit->id > 6);
            CHECK(hit->id < kMarkIdBase);
        }
    }
}

TEST_CASE("a drawing's mesh without a cap shows the part's through its cut; without an outline, "
          "no line round it") {
    // A red block drawn into the box, as above, cut at y = 10: capped, its cut is red; with
    // `cap: false` it is opened, and the box's own cap shows where it is cut. Then a block beside
    // the box, uncut, outlined as parts are, and drawn with no outline and no edges.
    @autoreleasepool {
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        const std::string blob =
            test::importBoxes({{{0, 0, 0}, {20, 20, 20}}}, GEO_TEST_WORKER_PATH);
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        unlink(blob.c_str());
        const auto block = [](double x0, double x1, const std::string& more) {
            return std::format(
                R"({{"kind": "mesh", "colour": "#ff0000",
                   "positions": [{0}, 4, 6, {1}, 4, 6, {0}, 16, 6, {1}, 16, 6,
                                 {0}, 4, 14, {1}, 4, 14, {0}, 16, 14, {1}, 16, 14],
                   "triangles": [0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4,
                                 2, 6, 7, 2, 7, 3, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5]{2}}})",
                x0, x1, more);
        };
        const auto render = [&](const std::string& items, bool cut) {
            const std::string drawings = R"([{"id": "d", "items": [)" + items + "]}]";
            const std::vector<GeoPlane> plane = {{{0.0, 10.0, 0.0}, {0.0, -1.0, 0.0}}};
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.azimuth_degrees = 0;
            options.elevation_degrees = 0;
            options.world_per_pixel = 0.2;
            options.look.style = GeoStyleTechnical;
            options.look.cast_shadow = false;
            options.drawings = drawings.data();
            options.drawings_length = drawings.size();
            options.pack_meshes = packHere;
            if (cut) {
                options.section_planes = plane.data();
                options.section_plane_count = 1;
            }
            engine::OffscreenView frame;
            std::string why;
            REQUIRE_MESSAGE(engine::prepareOffscreen(*renderer, segments, options, frame, why),
                            why);
            std::vector<u8> bgra = renderer->renderOffscreen(frame.view);
            REQUIRE(bgra.size() == usize(kWidth) * kHeight * 4);
            return bgra;
        };
        // The most red over a few pixels round a point.
        const auto redness = [](const std::vector<u8>& bgra, int cx, int cy) {
            int most = -255;
            for (int y = cy - 3; y <= cy + 3; ++y) {
                for (int x = cx - 3; x <= cx + 3; ++x) {
                    const usize i = (usize(y) * kWidth + usize(x)) * 4;
                    most = std::max(most, int(bgra[i + 2]) - (int(bgra[i]) + int(bgra[i + 1])) / 2);
                }
            }
            return most;
        };
        CHECK(redness(render(block(6, 14, ""), true), 200, kHeight / 2) > 60);
        CHECK(redness(render(block(6, 14, R"(, "cap": false)"), true), 200, kHeight / 2) < 10);

        // Beside the box, columns 300 to 340, rows 80 to 120: ink is dark, and the block's own
        // colour and the paper are not. Its outline and creases ink a band round it and across
        // it; without either, none.
        const auto ink = [](const std::vector<u8>& bgra) {
            usize dark = 0;
            for (int y = 70; y <= 130; ++y) {
                for (int x = 290; x <= 350; ++x) {
                    const usize i = (usize(y) * kWidth + usize(x)) * 4;
                    dark += bgra[i] < 90 && bgra[i + 1] < 90 && bgra[i + 2] < 90 ? 1 : 0;
                }
            }
            return dark;
        };
        const usize outlined = ink(render(block(30, 38, ""), false));
        const usize quiet =
            ink(render(block(30, 38, R"(, "outline": false, "edges": false)"), false));
        CAPTURE(outlined);
        CAPTURE(quiet);
        CHECK(outlined > 100);
        CHECK(quiet == 0);
    }
}

#endif
