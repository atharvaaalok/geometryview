// Renders a small assembly in every style and colour mode and compares each image with a golden one
// in Tests/golden. Set GEOMETRYVIEW_UPDATE_GOLDENS=1 to write the goldens instead, after checking
// the new images by eye. Needs the OCCT worker, since the assembly is STEP.
//
// Also the gallery's pictures: small, with light lines, on a clear background.
#include "base/json.h"
#include "core/offscreen_view.h"
#include "cut_fixture.h"
#include "drive_fixture.h"
#include "engine.h"
#include "engine/png.h"
#include "extension_fixture.h"
#include "gpu/renderer.h"
#include "model/face_state.h"
#include "model/triangles.h"
#include "render/style.h"
#include "step/step_import.h"
#include "step_fixture.h"
#include "tangent_fixture.h"
#include "triangle_fixture.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#include <cstdlib>
#include <doctest/doctest.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <unistd.h>
#include <vector>

using namespace geo;
namespace fs = std::filesystem;

#if defined(GEO_TEST_WORKER_PATH) && defined(GEO_TEST_GOLDEN_DIR)

namespace {

constexpr u32 kWidth = 480;
constexpr u32 kHeight = 300;

// BGRA pixels of a PNG, or nothing if it cannot be read: opaque, or with alpha and the colour
// premultiplied.
std::vector<u8> readPng(const std::string& path, u32& width, u32& height, bool alpha = false) {
    NSURL* url = [NSURL fileURLWithPath:@(path.c_str())];
    CGImageSourceRef source = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
    if (source == nullptr) {
        return {};
    }
    CGImageRef image = CGImageSourceCreateImageAtIndex(source, 0, nullptr);
    CFRelease(source);
    if (image == nullptr) {
        return {};
    }
    width = u32(CGImageGetWidth(image));
    height = u32(CGImageGetHeight(image));
    std::vector<u8> pixels(usize(width) * height * 4);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(
        pixels.data(), width, height, 8, usize(width) * 4, space,
        kCGBitmapByteOrder32Little |
            u32(alpha ? kCGImageAlphaPremultipliedFirst : kCGImageAlphaNoneSkipFirst));
    CGContextDrawImage(context, CGRectMake(0, 0, width, height), image);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    CGImageRelease(image);
    return pixels;
}

struct Difference {
    double mean = 0.0;    // mean absolute channel difference
    double changed = 0.0; // share of pixels with a channel more than 12 levels off
};

// Compares colour, or colour and alpha.
Difference compare(const std::vector<u8>& a, const std::vector<u8>& b, usize channels = 3) {
    Difference d;
    const usize pixels = a.size() / 4;
    u64 total = 0, changed = 0;
    for (usize p = 0; p < pixels; ++p) {
        int worst = 0;
        for (usize c = 0; c < channels; ++c) {
            const int delta = std::abs(int(a[p * 4 + c]) - int(b[p * 4 + c]));
            total += u64(delta);
            worst = std::max(worst, delta);
        }
        changed += worst > 12 ? 1 : 0;
    }
    d.mean = double(total) / double(pixels * channels);
    d.changed = double(changed) / double(pixels);
    return d;
}

// What `gcli annotate-check` holds a layer to, held here to GeometryView's own: in the picture
// `options` draws, labels laid out with nothing over another or off the view, no leader crossing,
// every pin drawn or counted, a focus seen, and turning round once, none going back and forth.
void checkLayout(const std::string& blob, GeoRenderOptions options) {
    GeoThumbnailer* thumbnailer = geo_thumbnailer_create(GEO_TEST_SHADER_LIBRARY);
    REQUIRE(thumbnailer != nullptr);
    options.check_layout = GeoLayoutCheckSteadiness;
    GeoThumbnail picture{};
    char error[256] = {};
    REQUIRE(geo_thumbnailer_render(thumbnailer, blob.c_str(), &options, &picture, error,
                                   sizeof(error)));
    REQUIRE(picture.layout_report != nullptr);
    const std::string report = picture.layout_report;
    CAPTURE(report);
    json::Value l;
    std::string why;
    REQUIRE(json::parse(report, l, why));
    for (const char* wrong : {"overlaps", "outside", "crossings", "missing", "stray"}) {
        CAPTURE(wrong);
        CHECK(l[wrong].asNumber() == 0.0);
    }
    CHECK(l["steadiness"]["frames"].asNumber() == 360.0);
    CHECK(l["steadiness"]["backAndForth"].asNumber() == 0.0);
    CHECK(l["steadiness"]["mostMoves"].asNumber() <= 4.0);
    CHECK(l["steadiness"]["unclean"].asNumber() == 0.0);
    if (options.focus != nullptr) {
        CHECK(l["focus"]["seen"].asBool());
    }
    geo_thumbnail_free(&picture);
    geo_thumbnailer_destroy(thumbnailer);
}

void comparePicture(const std::string& rendered, const std::string& name, bool alpha);

// Renders `options` and compares it with the golden image `name`, or replaces the golden. A picture
// of a layer has its labels checked too.
void checkGolden(const std::string& blob, const std::string& name,
                 const GeoRenderOptions& options) {
    CAPTURE(name);
    if (options.annotations != nullptr) {
        checkLayout(blob, options);
    }
    const std::string rendered = (fs::temp_directory_path() / name).string();
    REQUIRE(
        geo_render_blob_to_png(GEO_TEST_SHADER_LIBRARY, blob.c_str(), rendered.c_str(), &options));
    comparePicture(rendered, name, options.transparent);
}

// Compares the picture at `rendered` with the golden image `name`, or replaces the golden.
void comparePicture(const std::string& rendered, const std::string& name, bool alpha) {
    CAPTURE(name);
    const fs::path goldens = GEO_TEST_GOLDEN_DIR;
    if (std::getenv("GEOMETRYVIEW_UPDATE_GOLDENS") != nullptr) {
        fs::copy_file(rendered, goldens / name, fs::copy_options::overwrite_existing);
        return;
    }
    u32 w = 0, h = 0, gw = 0, gh = 0;
    const std::vector<u8> image = readPng(rendered, w, h, alpha);
    const std::vector<u8> golden = readPng((goldens / name).string(), gw, gh, alpha);
    REQUIRE_MESSAGE(!golden.empty(), "no golden image; run with GEOMETRYVIEW_UPDATE_GOLDENS");
    REQUIRE(w == gw);
    REQUIRE(h == gh);
    const Difference d = compare(image, golden, alpha ? 4 : 3);
    CAPTURE(d.mean);
    CAPTURE(d.changed);
    CHECK(d.mean < 1.0);
    CHECK(d.changed < 0.005);
    fs::remove(rendered);
}

} // namespace

TEST_CASE("every style and colour mode matches its golden image") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        static_assert(std::size(styles) == render::kStyleCount);
        const char* modes[] = {"material", "parts", "mono", "file"};
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            // Blueprint and Technical draw every part alike, so one mode covers them.
            const u32 modeCount = render::styleNamed(render::StyleName(style)).colorModes ? 4 : 1;
            for (u32 mode = 0; mode < modeCount; ++mode) {
                const std::string name = std::format("{}-{}.png", styles[style], modes[mode]);
                GeoRenderOptions options = geo_default_render_options();
                options.width = kWidth;
                options.height = kHeight;
                options.overlay = false;
                options.look.style = GeoStyle(style);
                options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
                options.look.color_mode = GeoColorMode(mode);
                checkGolden(blob, name, options);
            }
        }
        unlink(blob.c_str());
    }
}

// Cut across x and through its parts, where they stand on the housing and touch each other: the
// cut faces, their hatching and the outlines between them.
TEST_CASE("a section through the assembly matches its golden image") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        for (const GeoStyle style : {GeoStyleIllustration, GeoStyleMetal}) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.azimuth_degrees = 62.0;
            options.elevation_degrees = 30.0;
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            options.section.enabled[0] = true;
            options.section.position[0] = 0.45f;
            checkGolden(blob,
                        std::format("section-{}.png",
                                    style == GeoStyleIllustration ? "illustration" : "metal"),
                        options);
        }
        unlink(blob.c_str());
    }
}

// Bodies whose faces lie in one plane: each shared area whole, the first body's, with no line
// inside but where another body ends; a line where two meet end to end; a thin label over the body
// it is on. Whole, in perspective, and cut (render/ties.h; ties_gpu_test.mm checks every pixel).
TEST_CASE("bodies with faces in one plane match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importBoxes(test::flushBoxes(), GEO_TEST_WORKER_PATH);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.azimuth_degrees = 45.0;
        options.elevation_degrees = 35.0;
        options.look.color_mode = GeoColorParts;
        checkGolden(blob, "flush.png", options);
        options.perspective = true;
        checkGolden(blob, "flush-perspective.png", options);
        options.perspective = false;
        options.section.enabled[1] = true;
        options.section.position[1] = 0.5f;
        checkGolden(blob, "flush-section.png", options);
        unlink(blob.c_str());
    }
}

// Cuts through parts that overlap while standing on, beside or inside another: every cut face is
// solid, hatched as one part's to that part's own edges, with nothing showing through where two or
// three hold the same point. Along the parts, across them at a slant, and by two planes at once
// (ADR 0010; ties_gpu_test.mm checks every pixel).
TEST_CASE("cuts through parts that overlap match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importBoxes(test::overlappingBoxes(), GEO_TEST_WORKER_PATH);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.azimuth_degrees = 158.0;
        options.elevation_degrees = 24.0;
        options.look.color_mode = GeoColorParts;
        options.section.enabled[1] = true;
        options.section.position[1] = 0.5f;
        checkGolden(blob, "overlaps-section.png", options);
        options.perspective = true;
        options.look.style = GeoStyleMetal;
        checkGolden(blob, "overlaps-section-metal.png", options);
        options.look.style = GeoStyleTechnical;
        options.section.enabled[2] = true;
        options.section.position[2] = 0.45f;
        options.elevation_degrees = 40.0;
        checkGolden(blob, "overlaps-section-corner.png", options);
        unlink(blob.c_str());
    }
}

// The same cut drawn again is the same picture, to the bit. Its hatching reads screen derivatives,
// which are undefined after a fragment is discarded: taken there, the lines broke into dashes that
// changed from run to run (0.11.0), too few pixels for a golden's tolerance to see.
TEST_CASE("a section draws the same picture every time") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        for (const GeoStyle style : {GeoStyleIllustration, GeoStyleMetal, GeoStyleTechnical}) {
            CAPTURE(int(style));
            GeoRenderOptions options = geo_default_render_options();
            options.width = 1600;
            options.height = 1000;
            options.overlay = false;
            options.azimuth_degrees = 62.0;
            options.elevation_degrees = 30.0;
            options.look.style = style;
            options.section.enabled[0] = true;
            options.section.position[0] = 0.45f;
            std::vector<u8> first;
            for (int run = 0; run < 3; ++run) {
                const std::string rendered =
                    (fs::temp_directory_path() / std::format("section-again-{}.png", run)).string();
                REQUIRE(geo_render_blob_to_png(GEO_TEST_SHADER_LIBRARY, blob.c_str(),
                                               rendered.c_str(), &options));
                u32 w = 0, h = 0;
                std::vector<u8> image = readPng(rendered, w, h, false);
                fs::remove(rendered);
                REQUIRE(!image.empty());
                if (run == 0) {
                    first = std::move(image);
                    continue;
                }
                const Difference d = compare(image, first, 3);
                CAPTURE(run);
                // Metal's physical shading varies by a level or three along a few silhouette
                // pixels from run to run, as it did before 0.11: no pixel may move further. The
                // broken hatching moved whole dashes of lines.
                CHECK(d.changed == 0.0);
                if (style != GeoStyleMetal) {
                    CHECK(d.mean == 0.0);
                }
            }
        }
        unlink(blob.c_str());
    }
}

// An annotation layer's tones over the drive in every style: each tone on a part or on faces of the
// housing, the rest of it quiet. Then cut, where a part's cap keeps the part's own look, not a
// toned face's (ADR 0020).
// A focus over the drive: the stator core and winding over the rest as glass, in every style; the
// rest hidden; a face of the housing focused, the housing kept from the glass. Then the section at
// any plane: an oblique cut, and a box of six (ADR 0020, decision 8).
TEST_CASE("a focus and sections at any plane match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveFocus();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        options.focus = "core";
        options.focus_context = GeoFocusGlass;
        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        static_assert(std::size(styles) == render::kStyleCount);
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            options.look.style = GeoStyle(style);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            checkGolden(blob, std::format("focus-glass-{}.png", styles[style]), options);
        }
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.focus_context = GeoFocusHidden;
        checkGolden(blob, "focus-hidden.png", options);
        options.focus = "front";
        options.focus_context = GeoFocusGlass;
        checkGolden(blob, "focus-face.png", options);

        options.annotations = nullptr;
        options.annotations_length = 0;
        options.focus = nullptr;
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        options.section_planes = oblique.data();
        options.section_plane_count = u32(oblique.size());
        checkGolden(blob, "section-oblique.png", options);
        const std::vector<GeoPlane> box = test::driveBoxCut();
        options.section_planes = box.data();
        options.section_plane_count = u32(box.size());
        options.azimuth_degrees = 62.0;
        options.elevation_degrees = 30.0;
        checkGolden(blob, "section-box.png", options);
        unlink(blob.c_str());
    }
}

TEST_CASE("annotation tones match their golden images in every style") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveTones();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();

        // Every target resolves.
        GeoThumbnailer* thumbnailer = geo_thumbnailer_create(GEO_TEST_SHADER_LIBRARY);
        REQUIRE(thumbnailer != nullptr);
        GeoThumbnail picture{};
        char error[256] = {};
        REQUIRE(geo_thumbnailer_render(thumbnailer, blob.c_str(), &options, &picture, error,
                                       sizeof(error)));
        REQUIRE(picture.annotation_report != nullptr);
        const std::string report = picture.annotation_report;
        CAPTURE(report);
        CHECK(report.find(R"("targets":{"ok":7,"missing":0,"ambiguous":0,"stale":0,)") !=
              std::string::npos);
        geo_thumbnail_free(&picture);
        geo_thumbnailer_destroy(thumbnailer);

        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        static_assert(std::size(styles) == render::kStyleCount);
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            options.look.style = GeoStyle(style);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            checkGolden(blob, std::format("tones-{}.png", styles[style]), options);
        }
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.azimuth_degrees = 62.0;
        options.elevation_degrees = 30.0;
        options.section.enabled[0] = true;
        options.section.position[0] = 0.45f;
        checkGolden(blob, "tones-section.png", options);
        unlink(blob.c_str());
    }
}

// Triangle mode's marks on a mesh, seen at a slant so their sides show: the triangle under the
// pointer; a patch of selected ones, in a dark style; and both, cut by a section through the patch.
TEST_CASE("triangle marks match their golden images") {
    @autoreleasepool {
        std::unique_ptr<gpu::Renderer> renderer =
            gpu::Renderer::create(MTLCreateSystemDefaultDevice(), GEO_TEST_SHADER_LIBRARY);
        REQUIRE(renderer != nullptr);
        const test::TriangleSheet sheet;
        const auto triangle = [](int x, int y, int half) {
            return usize((y * test::TriangleSheet::kSquares + x) * 2 + half);
        };
        // Four squares by four around the sheet's middle.
        std::vector<TriangleMark> patch;
        for (int y = 18; y < 22; ++y) {
            for (int x = 18; x < 22; ++x) {
                for (int half = 0; half < 2; ++half) {
                    const model::PickedTriangle picked{
                        {0, 0, 0}, 0, 0, sheet.triangles[triangle(x, y, half)]};
                    patch.push_back(model::markOf(picked, kTriangleMarkSelected));
                }
            }
        }
        const double azimuth = 30.0 * std::numbers::pi / 180.0;
        const double elevation = 50.0 * std::numbers::pi / 180.0;
        const Vec3 slant =
            simd_make_double3(std::cos(elevation) * std::sin(azimuth),
                              -std::cos(elevation) * std::cos(azimuth), std::sin(elevation));
        u32 serial = 0;
        const auto draw = [&](const test::TriangleLook& look, std::optional<usize> hovered,
                              bool selected, const char* name) {
            test::TriangleView view(*renderer, sheet, look);
            model::FaceState state;
            state.resize(view.frame.scene.faceCounts());
            renderer->syncState(state);
            renderer->syncTriangleMarks({}, false);
            (void)renderer->renderOffscreen(view.frame.view, nullptr);
            if (hovered) {
                const std::optional<TriangleQuery> query =
                    view.queryAt(*renderer, sheet.middle(*hovered), ++serial);
                REQUIRE(query.has_value());
                renderer->queryTriangle(*query);
            }
            renderer->syncTriangleMarks(selected ? std::span<const TriangleMark>(patch)
                                                 : std::span<const TriangleMark>(),
                                        hovered.has_value());
            const std::vector<u8> pixels = renderer->renderOffscreen(view.frame.view, nullptr);
            const std::string rendered = (fs::temp_directory_path() / name).string();
            REQUIRE(engine::writePng(rendered.c_str(), pixels, test::TriangleView::kWidth,
                                     test::TriangleView::kHeight));
            comparePicture(rendered, name, false);
        };
        // Close enough that a triangle is some 50 pixels across, then the whole sheet, where the
        // patch's triangles are small and show as a region.
        const float close = 12.0f;
        draw({GeoStyleIllustration, slant, {}, close}, triangle(23, 17, 1), false,
             "triangle-hover.png");
        draw({GeoStyleBlueprint, slant, {}, close}, std::nullopt, true, "triangle-selected.png");
        test::TriangleLook cut{GeoStyleIllustration, slant, {}, close};
        cut.section.enabled[0] = true;
        cut.section.position[0] = 0.5f;
        draw(cut, triangle(16, 20, 0), true, "triangle-section.png");
        draw({GeoStyleIllustration, slant}, triangle(10, 30, 0), true, "triangle-small.png");
    }
}

// Marks in every style, half of each behind a part; then focused, in glass; cut; and in
// perspective.
TEST_CASE("marks match their golden images in every style") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveShapes();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        static_assert(std::size(styles) == render::kStyleCount);
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            options.look.style = GeoStyle(style);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            checkGolden(blob, std::format("marks-{}.png", styles[style]), options);
        }
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.focus = "ring";
        options.focus_context = GeoFocusGlass;
        checkGolden(blob, "marks-focus.png", options);
        options.focus = nullptr;
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        options.section_planes = oblique.data();
        options.section_plane_count = u32(oblique.size());
        checkGolden(blob, "marks-section.png", options);
        options.section_planes = nullptr;
        options.section_plane_count = 0;
        options.perspective = true;
        options.azimuth_degrees = 62.0;
        options.elevation_degrees = 30.0;
        checkGolden(blob, "marks-perspective.png", options);
        unlink(blob.c_str());
    }
}

// Dimensions' values at two pixels a point: level, upright and oblique, in three tones, in a light
// style and a dark; then one focused, the others stepping back.
TEST_CASE("dimensions' values match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveDimensions();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.pixels_per_point = 2.0f;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        for (const auto& [style, name] : {std::pair{GeoStyleIllustration, "illustration"},
                                          std::pair{GeoStyleBlueprint, "blueprint"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            checkGolden(blob, std::format("dimensions-{}.png", name), options);
        }
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        options.focus = "height";
        checkGolden(blob, "dimensions-focus.png", options);
        unlink(blob.c_str());
    }
}

// Pins at two pixels a point: one in each tone's shape, labels beside them or out on leaders, a
// count where four crowd, and a value among them; in a light style and a dark, then one focused,
// the rest stepping back.
TEST_CASE("pins and their labels match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::drivePins();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.pixels_per_point = 2.0f;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        for (const auto& [style, name] : {std::pair{GeoStyleIllustration, "illustration"},
                                          std::pair{GeoStyleBlueprint, "blueprint"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            checkGolden(blob, std::format("pins-{}.png", name), options);
        }
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        options.focus = "h2";
        checkGolden(blob, "pins-focus.png", options);
        unlink(blob.c_str());
    }
}

// The pins' layer with a ring drawn round the magnet, showing less before a focus: pins and
// labels, then pins alone; and beside one, the others' pins alone, then nothing of them.
TEST_CASE("an item's disclosure matches its golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        std::string pins = test::drivePins();
        const usize end = pins.rfind("]}");
        REQUIRE(end != std::string::npos);
        pins.insert(end, R"(, {"id": "ring", "title": "Ring", "tone": "caution", "shapes": [
            {"kind": "circle", "center": [30, 22, 10], "normal": [0, 0, 1], "radius": 7,
             "role": "result"}]})");
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.pixels_per_point = 2.0f;
        options.look.color_mode = GeoColorParts;
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        for (const auto& [show, focus, name] :
             {std::tuple{R"({"overview": "label"})", "", "disclosure-label.png"},
              std::tuple{R"({"overview": "pin"})", "", "disclosure-pin.png"},
              std::tuple{R"({"aside": "pin"})", "core", "aside-pin.png"},
              std::tuple{R"({"aside": "nothing"})", "core", "aside-nothing.png"}}) {
            std::string layer = pins;
            const usize title = layer.find(R"("title": "Pins",)");
            REQUIRE(title != std::string::npos);
            layer.insert(title, std::format(R"("show": {}, )", show));
            options.annotations = layer.data();
            options.annotations_length = layer.size();
            options.focus = focus[0] != '\0' ? focus : nullptr;
            checkGolden(blob, name, options);
        }
        unlink(blob.c_str());
    }
}

// The focus layer's core with a detail view of the winding's top: framed in a corner, its ring and
// letter at the spot; then in Technical, cut through the spot, where the detail is cut alike.
TEST_CASE("a detail view matches its golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        std::string layer = test::driveFocus();
        const std::string core = R"({"id": "core", "title": "Core",)";
        const usize at = layer.find(core);
        REQUIRE(at != std::string::npos);
        layer.insert(at + core.size(),
                     R"( "view": {"detail": {"at": [19, 7, 26], "size": 6, "letter": "B"}},)");
        GeoRenderOptions options = geo_default_render_options();
        options.width = 640; // a square needs 96 points at least: 120 here
        options.height = 400;
        options.overlay = false;
        options.pixels_per_point = 1.0f;
        options.look.color_mode = GeoColorParts;
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        options.focus = "core";
        checkGolden(blob, "detail.png", options);
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        const GeoPlane cut{{19.0, 7.0, 26.0}, {0.0, -1.0, 0.0}};
        options.section_planes = &cut;
        options.section_plane_count = 1;
        checkGolden(blob, "detail-section.png", options);
        unlink(blob.c_str());
    }
}

// Meshes drawn as parts are, in three styles; focused, in glass; and cut through the ball, which,
// closed, is capped.
TEST_CASE("annotation meshes match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string layer = test::driveMeshes();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.annotations = layer.data();
        options.annotations_length = layer.size();
        options.pack_meshes = test::packMeshesHere;
        for (const auto& [style, name] :
             {std::pair{GeoStyleIllustration, "illustration"},
              std::pair{GeoStyleTechnical, "technical"}, std::pair{GeoStyleStudio, "studio"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            checkGolden(blob, std::format("meshes-{}.png", name), options);
        }
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.focus = "block";
        options.focus_context = GeoFocusGlass;
        checkGolden(blob, "meshes-focus.png", options);
        options.focus = nullptr;
        // Through the ball's middle, its front half away: its cap faces the view.
        const GeoPlane cut{{0.0, 5.0, 0.0}, {0.0, -1.0, 0.0}};
        options.section_planes = &cut;
        options.section_plane_count = 1;
        checkGolden(blob, "meshes-section.png", options);
        unlink(blob.c_str());
    }
}

// Extensions' drawings over the drive, as a program draws them (ADR 0023): in a light style, a
// technical one and a dark one, cut, and in perspective. The WebGPU renderer draws the same scene
// as Metal (webgpu_test.mm); these hold both to how it looked when approved.
TEST_CASE("extensions' drawings match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string drawings = test::driveDrawings();
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.drawings = drawings.data();
        options.drawings_length = drawings.size();
        options.pack_meshes = test::packMeshesHere;
        for (const auto& [style, name] :
             {std::pair{GeoStyleIllustration, "illustration"},
              std::pair{GeoStyleTechnical, "technical"}, std::pair{GeoStyleStudio, "studio"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            checkGolden(blob, std::format("drawings-{}.png", name), options);
        }
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.section_planes = oblique.data();
        options.section_plane_count = u32(oblique.size());
        checkGolden(blob, "drawings-section.png", options);
        options.section_planes = nullptr;
        options.section_plane_count = 0;
        options.perspective = true;
        options.azimuth_degrees = 62.0;
        options.elevation_degrees = 30.0;
        checkGolden(blob, "drawings-perspective.png", options);
        unlink(blob.c_str());
    }
}

// Dimensions and arrows drawn over the drive, beside parts in the style's quiet look (protocol
// 2.3): a value on the far side, short spans with their arrows outside, a side given in the model,
// and arrows on lines. In Technical and a light style, and from behind, where the side still holds.
// Each is drawn twice, alike to the pixel.
TEST_CASE("extensions' dimensions and arrows match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string drawings = test::driveDrawnDimensions();
        const std::string appearances = test::driveQuiet();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.drawings = drawings.data();
        options.drawings_length = drawings.size();
        options.appearances = appearances.data();
        options.appearances_length = appearances.size();
        const auto twice = [&](const std::string& name) {
            CAPTURE(name);
            std::vector<u8> drawn[2];
            for (int n = 0; n < 2; ++n) {
                const std::string rendered = (fs::temp_directory_path() / name).string();
                REQUIRE(geo_render_blob_to_png(GEO_TEST_SHADER_LIBRARY, blob.c_str(),
                                               rendered.c_str(), &options));
                u32 w = 0, h = 0;
                drawn[n] = readPng(rendered, w, h);
                REQUIRE(!drawn[n].empty());
                fs::remove(rendered);
            }
            CHECK(drawn[0] == drawn[1]);
            checkGolden(blob, name, options);
        };
        for (const auto& [style, name] : {std::pair{GeoStyleTechnical, "technical"},
                                          std::pair{GeoStyleIllustration, "illustration"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            twice(std::format("drawings-dimensions-{}.png", name));
        }
        options.azimuth_degrees = 215.0;
        twice("drawings-dimensions-behind.png");
        unlink(blob.c_str());
    }
}

// A short dimension on the housing's front, which comes toward the eye to the right: its line runs
// on past its arrows outside, and both ends are seen, as the face they lie on is. Drawn hidden
// where the model hides it, it draws as much as drawn over the model.
TEST_CASE("a short dimension's arrows outside are seen where its face is") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.style = GeoStyleTechnical;
        options.look.cast_shadow = false;
        const auto red = [&](const char* hidden) {
            const std::string drawings = std::format(
                R"([{{"id": "short", "items": [{{"kind": "dimension", "from": [30, 0, 3],
                    "to": [32, 0, 3], "colour": "#ff0000", "hidden": "{}"}}]}}])",
                hidden);
            options.drawings = drawings.data();
            options.drawings_length = drawings.size();
            const std::string rendered =
                (fs::temp_directory_path() / "short-dimension.png").string();
            REQUIRE(geo_render_blob_to_png(GEO_TEST_SHADER_LIBRARY, blob.c_str(), rendered.c_str(),
                                           &options));
            u32 w = 0, h = 0;
            const std::vector<u8> pixels = readPng(rendered, w, h);
            fs::remove(rendered);
            usize count = 0;
            for (usize p = 0; p + 3 < pixels.size(); p += 4) { // BGRA
                count += pixels[p + 2] > 180 && pixels[p + 1] < 90 && pixels[p] < 90 ? 1 : 0;
            }
            return count;
        };
        const usize over = red("over");
        const usize seen = red("hide");
        CAPTURE(over);
        CAPTURE(seen);
        REQUIRE(over > 100);
        CHECK(double(seen) > 0.95 * double(over));
        unlink(blob.c_str());
    }
}

// Extensions' appearances over the drive: colours of their own, fainter, lit, hidden, toned, and a
// face toned and lit, in a light style, a technical one and a dark one, and cut.
TEST_CASE("extensions' appearances match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string appearances = test::driveAppearances();
        const std::vector<GeoPlane> oblique = test::driveObliqueCut();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.appearances = appearances.data();
        options.appearances_length = appearances.size();
        for (const auto& [style, name] :
             {std::pair{GeoStyleIllustration, "illustration"},
              std::pair{GeoStyleTechnical, "technical"}, std::pair{GeoStyleMetal, "metal"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            checkGolden(blob, std::format("appearances-{}.png", name), options);
        }
        options.look.style = GeoStyleIllustration;
        options.look.cast_shadow = true;
        options.section_planes = oblique.data();
        options.section_plane_count = u32(oblique.size());
        checkGolden(blob, "appearances-section.png", options);
        unlink(blob.c_str());
    }
}

// Fields on drawn meshes, keyed by legends on the view, in a light style, Blueprint (whose parts
// have no colour, but a field keeps its own) and a dark one; their labels laid out clean.
TEST_CASE("fields and their legends match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const std::string fields = test::driveFields();
        GeoRenderOptions options = geo_default_render_options();
        options.width = kWidth;
        options.height = kHeight;
        options.overlay = false;
        options.look.color_mode = GeoColorParts;
        options.drawings = fields.data();
        options.drawings_length = fields.size();
        options.pack_meshes = test::packMeshesHere;
        for (const auto& [style, name] :
             {std::pair{GeoStyleIllustration, "illustration"},
              std::pair{GeoStyleBlueprint, "blueprint"}, std::pair{GeoStyleStudio, "studio"}}) {
            options.look.style = style;
            options.look.cast_shadow = geo_style_casts_shadow(style);
            checkLayout(blob, options);
            checkGolden(blob, std::format("fields-{}.png", name), options);
        }
        unlink(blob.c_str());
    }
}

// The example styles package's two styles, as data over their bases, with the overlay: the sheet,
// the parts' colours, the light and the selection's colour theirs.
TEST_CASE("extensions' styles match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        for (const auto& [file, base] : {std::pair{"night-studio", GeoStyleStudio},
                                         std::pair{"sepia-print", GeoStyleIllustration}}) {
            const std::string style = test::exampleStyle(file);
            REQUIRE(!style.empty());
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.pixels_per_point = 1.0f; // the overlay as on a window this size
            options.look.color_mode = GeoColorParts;
            options.look.style = base;
            options.look.cast_shadow = geo_style_casts_shadow(base);
            options.style_data = style.data();
            options.style_data_length = style.size();
            checkGolden(blob, std::format("style-{}.png", file), options);
        }
        // One that can't be read fails the picture, saying why.
        GeoRenderOptions options = geo_default_render_options();
        const std::string bad = R"({"schema": "geometryview.style/1", "base": "nowhere"})";
        options.style_data = bad.data();
        options.style_data_length = bad.size();
        GeoThumbnailer* thumbnailer = geo_thumbnailer_create(GEO_TEST_SHADER_LIBRARY);
        REQUIRE(thumbnailer != nullptr);
        GeoThumbnail picture{};
        char error[256] = {};
        CHECK_FALSE(geo_thumbnailer_render(thumbnailer, blob.c_str(), &options, &picture, error,
                                           sizeof(error)));
        CHECK(std::string(error).starts_with("The style can't be read: "));
        geo_thumbnailer_destroy(thumbnailer);
        unlink(blob.c_str());
    }
}

// A picture on a clear sheet is the same picture: laid over the sheet's colour, it matches the
// frame drawn on the sheet. Styles with a flat sheet, so the colour is known; Illustration without
// paper grain, which is the sheet's.
TEST_CASE("a picture on a clear sheet, laid on the sheet, is the picture drawn on it") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        for (const GeoStyle style : {GeoStyleIllustration, GeoStyleMetal, GeoStyleTechnical}) {
            CAPTURE(int(style));
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.look.style = style;
            options.look.cast_shadow = true;
            options.look.grain = 0.0f;
            const std::string opaquePath = (fs::temp_directory_path() / "geo-opaque.png").string();
            const std::string clearPath = (fs::temp_directory_path() / "geo-clear.png").string();
            REQUIRE(geo_render_blob_to_png(GEO_TEST_SHADER_LIBRARY, blob.c_str(),
                                           opaquePath.c_str(), &options));
            options.transparent = true;
            REQUIRE(geo_render_blob_to_png(GEO_TEST_SHADER_LIBRARY, blob.c_str(), clearPath.c_str(),
                                           &options));
            u32 w = 0, h = 0;
            const std::vector<u8> opaque = readPng(opaquePath, w, h);
            std::vector<u8> clear = readPng(clearPath, w, h, true);
            REQUIRE(clear.size() == opaque.size());
            fs::remove(opaquePath);
            fs::remove(clearPath);

            // Clear at the corners, solid on the part, and a shadow that lets the sheet through.
            const auto alphaAt = [&](u32 x, u32 y) { return clear[(usize(y) * w + x) * 4 + 3]; };
            CHECK(alphaAt(0, 0) == 0);
            CHECK(alphaAt(w - 1, h - 1) == 0);
            CHECK(alphaAt(w / 2, h / 2) == 255);
            usize partial = 0;
            for (usize p = 0; p < clear.size() / 4; ++p) {
                partial += clear[p * 4 + 3] > 20 && clear[p * 4 + 3] < 235 ? 1 : 0;
            }
            CHECK(partial > 200); // the cast shadow, not only antialiased edges

            // Over the sheet: colour plus sheet times what the picture leaves uncovered.
            const render::Rgb sheet = render::styleNamed(render::StyleName(style)).sheet.top;
            const std::array<float, 3> bgr = {sheet.z * 255.0f, sheet.y * 255.0f, sheet.x * 255.0f};
            for (usize p = 0; p < clear.size() / 4; ++p) {
                const float uncovered = 1.0f - float(clear[p * 4 + 3]) / 255.0f;
                for (usize c = 0; c < 3; ++c) {
                    clear[p * 4 + c] =
                        u8(std::lround(std::min(255.0f, clear[p * 4 + c] + bgr[c] * uncovered)));
                }
            }
            const Difference d = compare(clear, opaque);
            CAPTURE(d.mean);
            CAPTURE(d.changed);
            CHECK(d.mean < 1.0);
            CHECK(d.changed < 0.005);
        }
        unlink(blob.c_str());
    }
}

// The gallery's pictures in every style: 256 pixels for a 128 point cell, lines at 0.4, on a clear
// sheet, compared in colour and alpha.
TEST_CASE("the gallery's small pictures match their golden images") {
    @autoreleasepool {
        const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = 256;
            options.height = 256;
            options.overlay = false;
            options.azimuth_degrees = 35.0;
            options.elevation_degrees = 30.0;
            options.look.style = GeoStyle(style);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            options.look.color_mode = GeoColorParts;
            options.line_scale = 0.4f;
            options.first_color = 2;
            options.transparent = true;
            checkGolden(blob, std::format("thumb-{}.png", styles[style]), options);
        }
        unlink(blob.c_str());
    }
}

// Tangent edges, where a part's surfaces meet smoothly: thinner and lighter than creases, in every
// style with lines, and in the gallery's small pictures too.
TEST_CASE("tangent edges match their golden images in every style") {
    @autoreleasepool {
        const std::string blob = test::importTangentBlock(GEO_TEST_WORKER_PATH);
        const char* styles[] = {"illustration", "metal",     "clay",
                                "blueprint",    "technical", "studio"};
        for (u32 style = 0; style < render::kStyleCount; ++style) {
            GeoRenderOptions options = geo_default_render_options();
            options.width = kWidth;
            options.height = kHeight;
            options.overlay = false;
            options.azimuth_degrees = 30.0;
            options.elevation_degrees = 30.0;
            options.look.style = GeoStyle(style);
            options.look.cast_shadow = geo_style_casts_shadow(options.look.style);
            checkGolden(blob, std::format("tangents-{}.png", styles[style]), options);

            options.width = options.height = 256;
            options.look.color_mode = GeoColorParts;
            options.line_scale = 0.4f;
            options.first_color = 2;
            options.transparent = true;
            checkGolden(blob, std::format("thumb-tangents-{}.png", styles[style]), options);
        }
        unlink(blob.c_str());
    }
}

// Kept pictures are keyed by kPictureDrawing, not the app's version (core/offscreen_view.h), so
// they are drawn again only when they look different. The thumbnail goldens show how they look:
// each drawing's goldens are recorded here, and new goldens need a new drawing.
TEST_CASE("the gallery's pictures look different only under a new kPictureDrawing") {
    // Drawing → hash of its thumbnail goldens. To record new goldens, add an entry for
    // kPictureDrawing + 1 and bump kPictureDrawing; never change an entry.
    const std::map<int, u64> drawings = {
        {1, 0x40b3f856cc0fc489ull}, // 0.5.0's pictures
        {2, 0x1e88528ae8b4e7bbull}, // 0.6.1's: no face covers a line lying on it
        {3, 0x2a1c0e8929cb4766ull}, // 0.9.0's: tangent edges, from here hashed with the drive's
    };
    // From drawing 3, the tangent block's pictures too: the drive has no smooth edges.
    std::vector<std::string> names;
    for (const char* style :
         {"illustration", "metal", "clay", "blueprint", "technical", "studio"}) {
        names.push_back(std::format("thumb-{}.png", style));
    }
    for (const char* style :
         {"illustration", "metal", "clay", "blueprint", "technical", "studio"}) {
        names.push_back(std::format("thumb-tangents-{}.png", style));
    }
    u64 hash = 0xcbf29ce484222325ull;
    for (const std::string& name : names) {
        std::ifstream in(fs::path(GEO_TEST_GOLDEN_DIR) / name, std::ios::binary);
        const std::vector<char> bytes{std::istreambuf_iterator<char>(in), {}};
        REQUIRE(!bytes.empty());
        for (const char byte : bytes) { // FNV-1a, over every golden in turn
            hash = (hash ^ u8(byte)) * 0x100000001b3ull;
        }
    }
    CAPTURE(std::format("{:#018x}", hash));
    CHECK(drawings.rbegin()->first == engine::kPictureDrawing);
    CHECK(drawings.rbegin()->second == hash);
}

#endif
