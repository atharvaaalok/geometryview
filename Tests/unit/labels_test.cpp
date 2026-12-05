// Labels' text and its layout (ADR 0020, decision 7; render/labels.h, annotate/layout.h): UTF-8
// read as drawings write it, every character the atlas holds found in it, text set by Plex Mono's
// single advance, and dimensions' values laid out beside their lines, the same natively and in
// WebAssembly.
#include "annotate/layer_set.h"
#include "annotate/layout.h"
#include "render/labels.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace geo;
using namespace geo::annotate;

TEST_CASE("UTF-8 is read a character at a time, and what is malformed as one U+FFFD each") {
    CHECK(render::codePoints("A") == std::vector<u32>{0x41});
    CHECK(render::codePoints("\xC3\xA9") == std::vector<u32>{0xE9}); // é
    CHECK(render::codePoints("\xE2\x8C\x80"
                             "30") == std::vector<u32>{0x2300, '3', '0'}); // ⌀30
    CHECK(render::codePoints("\xF0\x9F\x98\x80") == std::vector<u32>{0x1F600});
    CHECK(render::codePoints("").empty());
    CHECK(render::codePoints("\xC3") == std::vector<u32>{0xFFFD});             // cut short
    CHECK(render::codePoints("\xC0\xAF") == std::vector<u32>{0xFFFD, 0xFFFD}); // overlong
    CHECK(render::codePoints("\xED\xA0\x80") ==
          std::vector<u32>{0xFFFD, 0xFFFD, 0xFFFD});                 // a surrogate
    CHECK(render::codePoints("\xF4\x90\x80\x80").front() == 0xFFFD); // past U+10FFFF
    CHECK(render::codePoints("a\xFFz") == std::vector<u32>{'a', 0xFFFD, 'z'});
}

TEST_CASE("the atlas holds Latin, Greek and the drafting signs, each in its own cell") {
    CHECK(std::is_sorted(render::kLabelGlyphs.begin(), render::kLabelGlyphs.end()));
    CHECK(std::adjacent_find(render::kLabelGlyphs.begin(), render::kLabelGlyphs.end()) ==
          render::kLabelGlyphs.end());
    for (u32 k = 0; k < render::kLabelGlyphs.size(); ++k) {
        CHECK(render::labelCell(render::kLabelGlyphs[k]) == k);
    }
    CHECK(render::labelCell(' ') == 0u);
    CHECK(render::labelCell('?') == render::kLabelMissingCell);
    for (const u32 c : {0x2300u, 0x2220u, 0xB1u, 0xB0u, 0xD7u, 0xB5u, 0x3B1u, 0x3A9u, 0x394u,
                        0x2264u, 0x2265u, 0x2212u, 0x17Fu}) {
        CAPTURE(c);
        CHECK(render::labelCell(c).has_value());
    }
    for (const u32 c : {0x1Fu, 0x7Fu, 0x9Fu, 0x180u, 0x3A2u, 0x4E2Du, 0x1F600u, 0xFFFDu}) {
        CAPTURE(c);
        CHECK_FALSE(render::labelCell(c).has_value());
    }
    // The cells fit the atlas, a row of kLabelAtlasColumns at a time.
    const u32 rows = (u32(render::kLabelGlyphs.size()) + render::kLabelAtlasColumns - 1) /
                     render::kLabelAtlasColumns;
    CHECK(render::kLabelAtlasWidth == render::kLabelAtlasColumns * render::kLabelCellWidth);
    CHECK(render::kLabelAtlasHeight == rows * render::kLabelCellHeight);
}

TEST_CASE("text is set a single advance a character, spaces drawing nothing") {
    std::vector<LabelGlyph> glyphs;
    const u32 ink = render::packColor(1, 0, 0), halo = render::packColor(1, 1, 1);
    const std::vector<u32> text = render::codePoints("a b\xE4\xB8\xAD"); // a b 中
    CHECK(render::setLabelText(text, {10, 50}, 20, ink, halo, glyphs) == 1);
    REQUIRE(glyphs.size() == 3);
    const float scale = 20.0f / render::kLabelAtlasEm;
    CHECK(glyphs[0].scale == doctest::Approx(scale));
    CHECK(glyphs[0].origin.x == doctest::Approx(10.0f - render::kLabelCellPenX * scale));
    CHECK(glyphs[0].origin.y == doctest::Approx(50.0f - render::kLabelCellBaseline * scale));
    CHECK(glyphs[1].origin.x - glyphs[0].origin.x == doctest::Approx(2 * 0.6f * 20));
    CHECK(glyphs[2].origin.x - glyphs[0].origin.x == doctest::Approx(3 * 0.6f * 20));
    CHECK(glyphs[0].cell == *render::labelCell('a'));
    CHECK(glyphs[1].cell == *render::labelCell('b'));
    CHECK(glyphs[2].cell == render::kLabelMissingCell); // 中, which the atlas lacks
    CHECK(glyphs[0].ink == 0xFF0000FFu);
    CHECK(glyphs[0].halo == 0xFFFFFFFFu);
}

namespace {

Vec3 at(double x, double y, double z) {
    return simd_make_double3(x, y, z);
}

// Looking down -z at the origin, orthographic, two units high, on a view 200 by 100 pixels.
LabelView flatView() {
    LabelView view;
    view.viewport = {200, 100};
    view.pixelsPerPoint = 2.0f;
    return view;
}

Marks dimension(Vec3 from, Vec3 to, const char* text, u32 mark = 0, Tone tone = Tone::Note) {
    Marks marks;
    marks.texts.push_back({from, to, render::codePoints(text), mark, tone});
    return marks;
}

// The middle of the glyphs' box: their cells' tops and bottoms, the first's pen to the last's end.
simd_float2 middleOf(const std::vector<LabelGlyph>& glyphs) {
    const LabelGlyph& first = glyphs.front();
    const float scale = first.scale;
    const float left = first.origin.x + render::kLabelCellPenX * scale;
    const float right = glyphs.back().origin.x + render::kLabelCellPenX * scale +
                        render::kLabelAdvance * render::kLabelAtlasEm * scale;
    const float baseline = first.origin.y + render::kLabelCellBaseline * scale;
    return {(left + right) / 2, baseline - 0.349f * render::kLabelAtlasEm * scale};
}

} // namespace

TEST_CASE("a dimension's value is set level, above a level line, left of an upright one") {
    const LabelView view = flatView();
    const float em = kLabelPoints * 2.0f, gap = 6.0f, half = 0.349f * em;

    // From 75 to 125 pixels across, at 50 down.
    const LabelLayout level = layoutLabels(dimension(at(-0.5, 0, 0), at(0.5, 0, 0), "40"), view);
    REQUIRE(level.glyphs.size() == 2);
    CHECK(level.missing == 0);
    CHECK(middleOf(level.glyphs).x == doctest::Approx(100.0f).epsilon(1e-4));
    CHECK(middleOf(level.glyphs).y == doctest::Approx(50.0f - half - gap).epsilon(1e-4));
    CHECK(level.glyphs[0].scale == doctest::Approx(em / render::kLabelAtlasEm));

    // The same line turned end for end takes the same side.
    CHECK(layoutLabels(dimension(at(0.5, 0, 0), at(-0.5, 0, 0), "40"), view) == level);

    // Upright, from 25 to 75 down at 100 across: the text's half width clear of it, on its left.
    const LabelLayout upright = layoutLabels(dimension(at(0, -0.5, 0), at(0, 0.5, 0), "40"), view);
    REQUIRE(upright.glyphs.size() == 2);
    const float halfWidth = 0.6f * em;
    CHECK(middleOf(upright.glyphs).x == doctest::Approx(100.0f - halfWidth - gap).epsilon(1e-4));
    CHECK(middleOf(upright.glyphs).y == doctest::Approx(50.0f).epsilon(1e-4));
}

TEST_CASE("values are left out where cut away, off the view or behind the eye") {
    LabelView view = flatView();
    const Marks marks = dimension(at(-0.5, 0, 0), at(0.5, 0, 0), "40");

    // A plane cutting away x > 0 leaves the middle, at x 0, on its edge: kept. One past it cuts it.
    const simd_float4 keeps = {1, 0, 0, 0}, cuts = {1, 0, 0, 0.1f};
    view.sectionPlanes = std::span(&keeps, 1);
    CHECK(layoutLabels(marks, view).glyphs.size() == 2);
    view.sectionPlanes = std::span(&cuts, 1);
    CHECK(layoutLabels(marks, view).glyphs.empty());

    view = flatView();
    CHECK(layoutLabels(dimension(at(10, 0, 0), at(11, 0, 0), "40"), view).glyphs.empty());
    // At the view's top edge: below its line instead, whole.
    const LabelLayout below =
        layoutLabels(dimension(at(-0.5, 0.97, 0), at(0.5, 0.97, 0), "40"), view);
    REQUIRE(below.glyphs.size() == 2);
    CHECK(middleOf(below.glyphs).y == doctest::Approx(1.5f + 0.349f * 22.0f + 6.0f).epsilon(1e-4));
    // At its right edge, too long for either side: slid in, to be read whole.
    const LabelLayout edge =
        layoutLabels(dimension(at(1.97, 0.3, 0), at(1.99, 0.3, 0), "40"), view);
    REQUIRE(edge.glyphs.size() == 2);
    const float em = kLabelPoints * 2.0f;
    const float right = edge.glyphs[1].origin.x +
                        (render::kLabelCellPenX + render::kLabelAdvance * render::kLabelAtlasEm) *
                            edge.glyphs[1].scale;
    CHECK(right <= 200.0f - 0.15f * em + 1e-3f);
    CHECK(right >= 200.0f - 0.15f * em - 1e-3f);
    // Its line's middle just off the view: left out.
    CHECK(layoutLabels(dimension(at(2.01, 0.3, 0), at(2.03, 0.3, 0), "40"), view).glyphs.empty());

    view.camera.perspective = true;
    CHECK(layoutLabels(dimension(at(-0.1, 0, 0), at(0.1, 0, 0), "40"), view).glyphs.size() == 2);
    CHECK(layoutLabels(dimension(at(-0.1, 0, 2), at(0.1, 0, 2), "40"), view).glyphs.empty());
}

TEST_CASE("values take their tone's colour, a halo of the sheet's, and step back for a focus") {
    LabelView view = flatView();
    Marks marks = dimension(at(-0.5, 0.5, 0), at(0.5, 0.5, 0), "1", 0, Tone::Critical);
    marks.texts.push_back(
        {at(-0.5, -0.5, 0), at(0.5, -0.5, 0), render::codePoints("2"), 1, Tone::Accent});
    for (const render::StyleName style :
         {render::StyleName::Illustration, render::StyleName::Blueprint}) {
        view.style = style;
        view.markFocus = 0;
        const LabelLayout all = layoutLabels(marks, view);
        REQUIRE(all.glyphs.size() == 2);
        const render::ToneTable& tones = render::toneTable(style);
        CHECK(all.glyphs[0].ink == tones.swatches[usize(Tone::Critical)]);
        CHECK(all.glyphs[1].ink == tones.swatches[usize(Tone::Accent)]);
        // The sheet's colour where each stands: the first nearer its top.
        const render::Style& sheet = render::styleNamed(style);
        const float down = middleOf({all.glyphs[0]}).y / 100.0f;
        const render::Rgb expected =
            sheet.sheet.top + (sheet.sheet.bottom - sheet.sheet.top) * std::clamp(down, 0.0f, 1.0f);
        const u32 halo = all.glyphs[0].halo;
        CHECK(float(halo & 0xFF) / 255.0f == doctest::Approx(expected.x).epsilon(0.03));
        CHECK(float((halo >> 16) & 0xFF) / 255.0f == doctest::Approx(expected.z).epsilon(0.03));
        CHECK((halo >> 24) == 255u);

        view.markFocus = 2; // the second item's
        const LabelLayout focused = layoutLabels(marks, view);
        CHECK((focused.glyphs[0].ink >> 24) == 77u);
        CHECK((focused.glyphs[0].halo >> 24) == 77u);
        CHECK((focused.glyphs[1].ink >> 24) == 255u);
    }
}

TEST_CASE("characters the atlas lacks are drawn as question marks and counted") {
    const LabelLayout layout =
        layoutLabels(dimension(at(-0.5, 0, 0), at(0.5, 0, 0), "\xE4\xB8\xAD 5"), flatView());
    CHECK(layout.missing == 1);
    REQUIRE(layout.glyphs.size() == 2);
    CHECK(layout.glyphs[0].cell == render::kLabelMissingCell);
}

TEST_CASE("the report lists the dimensions whose text has characters the labels can't draw") {
    const std::string text = R"({"schema": "geometryview.annotations/1", "id": "d", "title": "D",
        "items": [{"id": "a", "title": "A", "shapes": [
            {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": "⌀ 12"},
            {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": "中文 3"}]}]})";
    Layer layer;
    std::string error;
    REQUIRE(readLayer(text, layer, error));
    const std::string report = reportJson(layer, 0, {});
    CAPTURE(report);
    CHECK(report.find(R"("missingGlyphs":[{"item":"a","shape":1,"count":2}])") !=
          std::string::npos);
    REQUIRE(layer.items.size() == 1);
    layer.items[0].shapes.pop_back();
    CHECK(reportJson(layer, 0, {}).find("missingGlyphs") == std::string::npos);
}

TEST_CASE("a layout comes out the same, byte for byte, natively and in WebAssembly") {
    // An oblique view in perspective, of values at many angles: their glyphs hashed, and the hash
    // the same in either build. The camera is projected by the layout itself, as nav::Camera
    // isn't built the same in both.
    LabelView view;
    view.viewport = {1280, 720};
    view.pixelsPerPoint = 2.0f;
    view.camera.perspective = true;
    // A pose given exactly, not worked out, so the test's own arithmetic can't differ.
    view.camera.position = at(138, 40, 42); // about 150 from the origin, facing it
    view.camera.orientation = simd_quaternion(0.36, 0.48, 0.64, 0.48);
    Marks marks;
    for (u32 k = 0; k < 24; ++k) {
        const Vec3 from = at(double(k % 5) * 7 - 14, double(k / 5) * 9 - 18, double(k));
        const Vec3 to = from + at(13.0 - double(k), 2.0 * double(k) - 20, 5);
        marks.texts.push_back({from, to,
                               render::codePoints("\xE2\x8C\x80"
                                                  "12.5 \xC2\xB1"
                                                  "0.1"),
                               k, Tone(k % 6)});
    }
    const LabelLayout layout = layoutLabels(marks, view);
    CHECK(layout.glyphs.size() > 200);
    CHECK(layoutLabels(marks, view) == layout);
    u64 hash = 0xCBF29CE484222325ull;
    const auto* bytes = reinterpret_cast<const u8*>(layout.glyphs.data());
    for (usize i = 0; i < layout.glyphs.size() * sizeof(LabelGlyph); ++i) {
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    }
    CAPTURE(layout.glyphs.size());
    CHECK(hash == 0xD494DA99A88145BFull);
}
