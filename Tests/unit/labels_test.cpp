// Labels' text and its layout (ADR 0020, decision 7; render/labels.h, annotate/layout.h): UTF-8
// read as drawings write it, every character the atlas holds found in it, text set by Plex Mono's
// single advance, and dimensions' values laid out beside their lines, the same natively and in
// WebAssembly.
#include "annotate/check.h"
#include "annotate/layout.h"
#include "kit/layer_set.h"
#include "render/labels.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

using namespace geo;
using namespace geo::annotate;
using namespace geo::kit;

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

// A drawing's dimension from `from` to `to`, standing `offset` points off them, its value "40".
Marks drawnDimension(Vec3 from, Vec3 to, float offset) {
    Marks marks = dimension(from, to, "40");
    marks.items.push_back({kDrawnLayer, 0, std::nullopt, {}});
    marks.texts[0].offset = offset;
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

TEST_CASE("a drawing's dimension's value stands off with its line, in its own size and colour") {
    const LabelView view = flatView();
    const float gap = 6.0f;
    // A level line from 75 to 125 pixels across, at 50 down, standing 10 points (20 pixels) up the
    // screen; its value beside it there, 10 points high, red at half opacity.
    Marks marks = drawnDimension(at(-0.5, 0, 0), at(0.5, 0, 0), 10.0f);
    marks.texts[0].size = 10.0f;
    marks.texts[0].color = 0xFF0000FFu;
    marks.texts[0].opacity = 0.5f;
    const LabelLayout stood = layoutLabels(marks, view);
    REQUIRE(stood.glyphs.size() == 2);
    const float em = 20.0f, half = 0.349f * em;
    CHECK(stood.glyphs[0].scale == doctest::Approx(em / render::kLabelAtlasEm));
    CHECK(middleOf(stood.glyphs).x == doctest::Approx(100.0f).epsilon(1e-4));
    CHECK(middleOf(stood.glyphs).y == doctest::Approx(50.0f - 20.0f - half - gap).epsilon(1e-4));
    CHECK(stood.glyphs[0].ink == 0x800000FFu);

    // Standing the other way, below its points, its value below its line, on its far side from
    // what it measures; above it, between the line and its points, only where there is no room.
    marks.texts[0].offset = -10.0f;
    const LabelLayout below = layoutLabels(marks, view);
    REQUIRE(below.glyphs.size() == 2);
    CHECK(middleOf(below.glyphs).y == doctest::Approx(50.0f + 20.0f + half + gap).epsilon(1e-4));
    CHECK(checkLayout(marks, view, below).valuesInside == 0);
    LabelView low = view;
    low.insets.bottom = 26.0;
    const LabelLayout inside = layoutLabels(marks, low);
    REQUIRE(inside.glyphs.size() == 2);
    CHECK(middleOf(inside.glyphs).y == doctest::Approx(50.0f + 20.0f - half - gap).epsilon(1e-4));

    // Stood off the view: left out.
    marks.texts[0].offset = 60.0f;
    CHECK(layoutLabels(marks, view).glyphs.empty());
}

TEST_CASE("a drawing's dimension's side, in the model, is the side it stands off toward") {
    // Looking down -z: a level line from 75 to 125 pixels across at 50 down, standing 5 points
    // off toward -y in the model, down the screen; its value past it, below.
    const LabelView view = flatView();
    const float gap = 6.0f, half = 0.349f * kLabelPoints * 2.0f;
    Marks marks = drawnDimension(at(-0.5, 0, 0), at(0.5, 0, 0), 5.0f);
    marks.texts[0].side = at(0, -1, 0);
    const std::optional<DimensionOnView> on = dimensionOnView(marks.texts[0], view);
    REQUIRE(on);
    CHECK(on->across.x == doctest::Approx(0.0f));
    CHECK(on->across.y == doctest::Approx(1.0f));
    CHECK(on->line.y == doctest::Approx(60.0f));
    const LabelLayout below = layoutLabels(marks, view);
    REQUIRE(below.glyphs.size() == 2);
    CHECK(middleOf(below.glyphs).y == doctest::Approx(60.0f + half + gap).epsilon(1e-4));
    // A negative offset, away from its side.
    marks.texts[0].offset = -5.0f;
    CHECK(dimensionOnView(marks.texts[0], view)->line.y == doctest::Approx(40.0f));
    // A side seen along the line, or end on, says nothing: up the screen, as without one.
    marks.texts[0].offset = 5.0f;
    marks.texts[0].side = at(1, 0, 0.5);
    CHECK(dimensionOnView(marks.texts[0], view)->line.y == doctest::Approx(40.0f));
    marks.texts[0].side = at(0, 0, 1);
    CHECK(dimensionOnView(marks.texts[0], view)->line.y == doctest::Approx(40.0f));
}

TEST_CASE("a drawing's dimension too short for its value has it in line, past its arrows outside") {
    const LabelView view = flatView();
    const float em = kLabelPoints * 2.0f, gap = 6.0f, halfWidth = 0.6f * em;
    // Ten pixels, five points, standing 10 points (20 pixels) up: its arrows outside its line, run
    // on 15 points (30 pixels) past each; its value right of it, a gap past that, in line.
    Marks marks = drawnDimension(at(-0.1, 0, 0), at(0.1, 0, 0), 10.0f);
    marks.texts[0].outside = true;
    const LabelLayout layout = layoutLabels(marks, view);
    REQUIRE(layout.glyphs.size() == 2);
    CHECK(middleOf(layout.glyphs).x == doctest::Approx(100.0f + 5.0f + 30.0f + gap + halfWidth));
    CHECK(middleOf(layout.glyphs).y == doctest::Approx(30.0f));
    const LayoutProblems problems = checkLayout(marks, view, layout);
    CHECK(problems.crossedArrows == 0);
    CHECK(problems.valuesInside == 0);
    CHECK(problems.clean());

    // Near the view's right edge: left of it.
    marks = drawnDimension(at(1.5, 0, 0), at(1.7, 0, 0), 10.0f);
    marks.texts[0].outside = true;
    const LabelLayout left = layoutLabels(marks, view);
    REQUIRE(left.glyphs.size() == 2);
    CHECK(middleOf(left.glyphs).x == doctest::Approx(180.0f - 5.0f - 30.0f - gap - halfWidth));

    // Upright, from 15 to 25 pixels down: its value below it first.
    marks = drawnDimension(at(0, 0.5, 0), at(0, 0.7, 0), 0.0f);
    marks.texts[0].outside = true;
    const LabelLayout upright = layoutLabels(marks, view);
    REQUIRE(upright.glyphs.size() == 2);
    const float capHalf = 0.349f * em;
    CHECK(middleOf(upright.glyphs).x == doctest::Approx(100.0f));
    CHECK(middleOf(upright.glyphs).y == doctest::Approx(20.0f + 5.0f + 30.0f + gap + capHalf));

    // Long enough for its arrows inside, and its value between its points: as before.
    marks = drawnDimension(at(-0.5, 0, 0), at(0.5, 0, 0), 10.0f);
    marks.texts[0].outside = true;
    const LabelLayout roomy = layoutLabels(marks, view);
    REQUIRE(roomy.glyphs.size() == 2);
    CHECK(middleOf(roomy.glyphs).x == doctest::Approx(100.0f));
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

TEST_CASE("the report lists the labels and values with characters the labels can't draw") {
    // Item a's second value; item b's label, as far as its pin shows it: the forty characters it
    // keeps hold one character the atlas lacks, the rest cut away hold two.
    const std::string text = R"({"schema": "geometryview.annotations/1", "id": "d", "title": "D",
        "items": [{"id": "a", "title": "A", "label": "Fine", "shapes": [
            {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": "⌀ 12"},
            {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": "中文 3"}]},
          {"id": "b", "title": "B", "label": "中234567890123456789012345678901234567890中中",
           "anchor": [0, 0, 0]}]})";
    Layer layer;
    std::string error;
    REQUIRE(readLayer(text, layer, error));
    const std::string report = reportJson(layer, 0, {});
    CAPTURE(report);
    CHECK(report.find(R"("missingGlyphs":[{"item":"a","shape":1,"count":2},)"
                      R"({"item":"b","label":true,"count":1}])") != std::string::npos);
    REQUIRE(layer.items.size() == 2);
    layer.items.pop_back();
    layer.items[0].shapes.pop_back();
    CHECK(reportJson(layer, 0, {}).find("missingGlyphs") == std::string::npos);
}

namespace {

// A pinned item at `anchor`, with a label, in a tone.
void pin(Marks& marks, Vec3 anchor, const char* label, Tone tone) {
    const u32 mark = u32(marks.items.size());
    marks.items.push_back({0, mark, std::nullopt, {}});
    marks.pins.push_back({anchor, render::codePoints(label), mark, tone, {}, 1.0f, 0});
}

// `count` pinned items scattered through a box `size` across round the origin, each labelled
// "Check" and its number and a few letters more, the tones in turn.
Marks scatter(u32 count, double size, u32 seed = 7) {
    Marks marks;
    u32 state = seed;
    const auto next = [&] {
        state = state * 1664525u + 1013904223u;
        return double(state >> 8) / double(1u << 24) - 0.5;
    };
    for (u32 k = 0; k < count; ++k) {
        const Vec3 p = at(next() * size, next() * size, next() * size * 0.3);
        const std::string label = "Check " + std::to_string(k) + std::string("abcdefgh", k % 9);
        pin(marks, p, label.c_str(), Tone(k % kToneCount));
    }
    return marks;
}

// Looking at the origin from `azimuth` and `elevation`, in degrees, orthographic, framing a box
// `size` across.
LabelView looking(double azimuth, double elevation, double size, u32 width, u32 height) {
    LabelView view;
    view.viewport = {double(width), double(height)};
    view.pixelsPerPoint = 2.0f;
    const double a = azimuth * 3.141592653589793 / 180.0, e = elevation * 3.141592653589793 / 180.0;
    view.camera.lookAt(at(std::cos(e) * std::sin(a), -std::cos(e) * std::cos(a), std::sin(e)) *
                           (size * 4.0),
                       at(0, 0, 0), at(0, 0, 1));
    view.camera.orthoHalfHeight = 0.6 * size * std::max(1.0, double(height) / double(width) * 1.0);
    return view;
}

// Checks a layout of pinned items (annotate/check.h): nothing over anything else, every label in
// the clear area, no leader crossing another or anything but its own pin and label, and every pin
// on the view drawn or counted.
void checkClean(const Marks& marks, const LabelView& view, const LabelLayout& layout) {
    const LayoutProblems problems = checkLayout(marks, view, layout);
    CAPTURE(layoutProblemsJson(problems, nullptr));
    CHECK(problems.overlaps == 0);
    CHECK(problems.outside == 0);
    CHECK(problems.crossings == 0);
    CHECK(problems.missing == 0);
    CHECK(problems.stray == 0);
}

} // namespace

TEST_CASE("a pinned item's pin stands at its anchor in its tone's shape, its label to its right") {
    Marks marks;
    pin(marks, at(0, 0, 0), "Hole", Tone::Caution);
    const LabelView view = flatView();
    const LabelLayout layout = layoutLabels(marks, view);
    REQUIRE(layout.glyphs.size() == 5);
    const LabelGlyph& shape = layout.glyphs[0];
    CHECK(shape.cell == u32(kLabelDiamond));
    CHECK(shape.origin.x == doctest::Approx(100.0f));
    CHECK(shape.origin.y == doctest::Approx(50.0f));
    CHECK(shape.scale == doctest::Approx(9.0f)); // 4.5 points
    const render::ToneTable& tones = render::toneTable(view.style);
    CHECK(shape.ink == tones.swatches[usize(Tone::Caution)]);
    CHECK((shape.bounds >> 24) == 255u); // an outline
    // "Hole" beside it, to the right: its pen past the pin, its gap and its halo's room.
    const float em = 22.0f;
    CHECK(layout.glyphs[1].cell == *render::labelCell('H'));
    const float pen = layout.glyphs[1].origin.x + render::kLabelCellPenX * layout.glyphs[1].scale;
    CHECK(pen == doctest::Approx(100.0f + 9.0f + 3.0f + 6.0f + 0.15f * em));
    CHECK(middleOf({layout.glyphs.begin() + 1, layout.glyphs.end()}).y ==
          doctest::Approx(50.0f).epsilon(0.03));
    // Its pin and its label can each be clicked.
    REQUIRE(layout.hits.size() == 2);
    CHECK_FALSE(layout.hits[0].label);
    CHECK(layout.hits[1].label);
    CHECK(layout.hitAt(100, 50) == &layout.hits[0]);
    CHECK(layout.hitAt(140, 50) == &layout.hits[1]);
    CHECK(layout.hitAt(20, 20) == nullptr);

    // Where the right has no room, it goes left.
    Marks edge;
    pin(edge, at(0.6, 0, 0), "Hole", Tone::Caution); // at 160 across
    const LabelLayout left = layoutLabels(edge, view);
    REQUIRE(left.glyphs.size() == 5);
    CHECK(left.glyphs[4].origin.x < 160.0f);
}

TEST_CASE("labels and pins keep out of the overlay's cube and scale bar") {
    Marks marks;
    pin(marks, at(0, 0, 0), "A", Tone::Note);      // at 100, 50
    pin(marks, at(-0.6, 0.6, 0), "B", Tone::Note); // at 70, 20
    LabelView view = flatView();
    view.keepOut[0] = simd_make_float4(110, 0, 200, 100); // the view's right
    view.keepOut[1] = simd_make_float4(50, 0, 90, 35);    // over B
    const LabelLayout layout = layoutLabels(marks, view);
    // A's pin, and its label on its left; B's pin left out, with its label.
    REQUIRE(layout.hits.size() == 2);
    CHECK(layout.hits[0].mark == 0);
    CHECK(layout.hits[1].label);
    CHECK(layout.hits[1].rect.z <= 100.0f);
    // B, left out by the cube, isn't missing; nothing is over either area.
    checkClean(marks, view, layout);
    LabelLayout over = layout;
    LabelHit inside;
    inside.rect = simd_make_float4(120, 10, 130, 20);
    inside.mark = 1;
    over.hits.push_back(inside);
    CHECK(checkLayout(marks, view, over).outside == 1);
}

TEST_CASE("pins that crowd become a count of them, in the strongest tone among them") {
    Marks marks;
    pin(marks, at(0, 0, 0), "Note", Tone::Note);
    pin(marks, at(0.02, 0, 0), "Critical", Tone::Critical);
    pin(marks, at(0, 0.03, 0), "Reference", Tone::Reference);
    pin(marks, at(0.7, 0.3, 0), "Alone", Tone::Accent); // far off
    LabelView view = flatView();
    view.viewport = {400, 200}; // a unit is 100 pixels
    const LabelLayout layout = layoutLabels(marks, view);
    // The count's disc, in the critical tone, its "×3"; the lone pin; its label.
    const auto count = std::find_if(layout.glyphs.begin(), layout.glyphs.end(),
                                    [](const LabelGlyph& g) { return g.cell == kLabelCircle; });
    REQUIRE(count != layout.glyphs.end());
    CHECK(count->ink == render::toneTable(view.style).swatches[usize(Tone::Critical)]);
    CHECK(std::count_if(layout.glyphs.begin(), layout.glyphs.end(), [](const LabelGlyph& g) {
              return g.cell == *render::labelCell('3');
          }) == 1);
    const auto counts = std::count_if(layout.hits.begin(), layout.hits.end(),
                                      [](const LabelHit& h) { return h.count == 3; });
    CHECK(counts == 1);
    const LabelHit& hit = *std::find_if(layout.hits.begin(), layout.hits.end(),
                                        [](const LabelHit& h) { return h.count == 3; });
    CHECK(hit.anchors.min.x == doctest::Approx(0.0));
    CHECK(hit.anchors.max.x == doctest::Approx(0.02));
    CHECK(hit.anchors.max.y == doctest::Approx(0.03));
    // Only the lone one is labelled.
    CHECK(std::count_if(layout.hits.begin(), layout.hits.end(),
                        [](const LabelHit& h) { return h.label; }) == 1);
    checkClean(marks, view, layout);

    // Focused, one stands alone with its label; the two that crowded with it are left out while
    // it is focused, under it. The one far off stays.
    view.markFocus = 1 + 1; // "Critical"
    const LabelLayout focused = layoutLabels(marks, view);
    CHECK(std::count_if(focused.hits.begin(), focused.hits.end(),
                        [](const LabelHit& h) { return h.count > 1; }) == 0);
    CHECK(std::count_if(focused.hits.begin(), focused.hits.end(),
                        [](const LabelHit& h) { return !h.label; }) == 2);
    checkClean(marks, view, focused);
    const auto labelled = std::find_if(focused.hits.begin(), focused.hits.end(),
                                       [](const LabelHit& h) { return h.label && h.mark == 1; });
    CHECK(labelled != focused.hits.end());
    // The focused pin is drawn last of the shapes, over the rest, at full ink.
    const auto lastShape =
        std::find_if(focused.glyphs.rbegin(), focused.glyphs.rend(),
                     [](const LabelGlyph& g) { return g.cell >= kLabelShapeBase; });
    REQUIRE(lastShape != focused.glyphs.rend());
    CHECK(lastShape->cell == u32(kLabelTriangle));
    CHECK((lastShape->ink >> 24) == 255u);
}

TEST_CASE("a count reads as how many, and lists its items' labels while the pointer is on it") {
    Marks marks;
    pin(marks, at(0, 0, 0), "1", Tone::Note);
    pin(marks, at(0.02, 0, 0), "4", Tone::Critical);
    pin(marks, at(0, 0.03, 0), "", Tone::Reference); // a pin alone, unlabelled
    LabelView view = flatView();
    view.viewport = {400, 200};
    const LabelLayout layout = layoutLabels(marks, view);
    // "×3", never a "3" alone, which would read as an item's label.
    const auto cells = [](const LabelLayout& l, u32 code) {
        return std::count_if(l.glyphs.begin(), l.glyphs.end(), [&](const LabelGlyph& g) {
            return g.cell == *render::labelCell(code);
        });
    };
    CHECK(cells(layout, 0x00D7) == 1);
    CHECK(cells(layout, '3') == 1);
    const auto count = std::find_if(layout.hits.begin(), layout.hits.end(),
                                    [](const LabelHit& h) { return h.count == 3; });
    REQUIRE(count != layout.hits.end());
    CHECK(std::none_of(layout.hits.begin(), layout.hits.end(),
                       [](const LabelHit& h) { return h.listOf != 0; }));

    // The pointer on it: its labelled items, a line each in rank, the strongest tone first, then
    // how many more; each line names its item and the count it lists.
    view.countHover = count->mark + 1;
    const LabelLayout listed = layoutLabels(marks, view);
    std::vector<LabelHit> lines;
    std::copy_if(listed.hits.begin(), listed.hits.end(), std::back_inserter(lines),
                 [](const LabelHit& h) { return h.listOf != 0; });
    REQUIRE(lines.size() == 2);
    CHECK(lines[0].mark == 1); // "4", critical
    CHECK(lines[1].mark == 0); // "1"
    for (const LabelHit& line : lines) {
        CHECK(line.listOf == count->mark + 1);
        CHECK(line.label);
        CHECK(line.count == 1);
        CHECK(float(line.rect.y) < float(line.rect.w)); // a box: its top above its bottom
    }
    CHECK(float(lines[0].rect.y) < float(lines[1].rect.y)); // one under the other
    CHECK(cells(listed, '+') == 1);                         // "+1 more": the unlabelled one
    // Each line's item's tone, by its shape, as the disc shows the strongest only.
    const auto shapes = [](const LabelLayout& l, u32 cell) {
        return std::count_if(l.glyphs.begin(), l.glyphs.end(),
                             [&](const LabelGlyph& g) { return g.cell == cell; });
    };
    CHECK(shapes(listed, kLabelShapeBase + u32(Tone::Critical)) ==
          shapes(layout, kLabelShapeBase + u32(Tone::Critical)) + 1);
    CHECK(shapes(listed, kLabelShapeBase + u32(Tone::Note)) ==
          shapes(layout, kLabelShapeBase + u32(Tone::Note)) + 1);
    // The line the pointer is on, underlined.
    CHECK(shapes(listed, kLabelLine) == shapes(layout, kLabelLine));
    view.countLit = lines[1].mark + 1;
    CHECK(shapes(layoutLabels(marks, view), kLabelLine) == shapes(layout, kLabelLine) + 1);
    view.countLit = 0;
    // The count stays as it was; its lines' hits meet its own and one another's, so the pointer
    // passes from it down the list with the list shown all the way.
    const auto still = std::find_if(listed.hits.begin(), listed.hits.end(),
                                    [](const LabelHit& h) { return h.count == 3; });
    REQUIRE(still != listed.hits.end());
    CHECK(float(still->rect.z) == float(lines[0].rect.x));
    CHECK(float(lines[0].rect.w) == float(lines[1].rect.y));
    checkClean(marks, view, listed);

    // Many: five lines, then how many more.
    Marks many;
    for (u32 k = 0; k < 9; ++k) {
        pin(many, at(0.004 * k, 0, 0), std::to_string(k + 1).c_str(), Tone::Note);
    }
    const LabelLayout crowd = layoutLabels(many, view);
    const auto head = std::find_if(crowd.hits.begin(), crowd.hits.end(),
                                   [](const LabelHit& h) { return h.count == 9; });
    REQUIRE(head != crowd.hits.end());
    view.countHover = head->mark + 1;
    const LabelLayout opened = layoutLabels(many, view);
    CHECK(std::count_if(opened.hits.begin(), opened.hits.end(),
                        [](const LabelHit& h) { return h.listOf != 0; }) == kCountListLines - 1);
    CHECK(cells(opened, '+') == 1); // "+4 more"
}

TEST_CASE("a count never lies over a pin or count it doesn't count, from any side") {
    // Brief 08 of the geometry linter: 500 findings on a plate, a jittered 25 by 20 grid 48 apart,
    // all critical, on a view 960 by 600 at one pixel a point. A count's disc is wider than a pin
    // and grows with its digits, so joining one count to another can make it reach a third; that
    // went on past the passes the layout gave it, and counts were drawn over pins they didn't
    // count. Joined until no disc reaches another, each side is clean.
    Marks marks;
    u32 state = 11;
    const auto jitter = [&](double size) {
        state = state * 1664525u + 1013904223u;
        return (double(state >> 8) / double(1u << 24) - 0.5) * size;
    };
    for (u32 column = 0; column < 25; ++column) {
        for (u32 row = 0; row < 20; ++row) {
            const std::string label = "Pin " + std::to_string(column * 20 + row);
            pin(marks,
                at(48.0 * column - 576.0 + jitter(0.3), 48.0 * row - 456.0 + jitter(1.2),
                   jitter(8.0)),
                label.c_str(), Tone::Critical);
        }
    }
    // Framed so the grid is a mix of pins and counts, and mostly counts; at 8 passes, 4 and 8 of
    // these 72 sides weren't clean.
    for (const double size : {800.0, 1000.0}) {
        for (int azimuth = 0; azimuth < 360; azimuth += 5) {
            CAPTURE(size);
            CAPTURE(azimuth);
            LabelView view = looking(azimuth, 25, size, 960, 600);
            view.pixelsPerPoint = 1.0f;
            checkClean(marks, view, layoutLabels(marks, view));
        }
    }
    LabelView view = looking(350, 25, 900.0, 960, 600);
    view.pixelsPerPoint = 1.0f;
    const Steadiness steadiness = checkSteadiness(marks, view);
    CHECK(steadiness.unclean == 0);
    CHECK(steadiness.backAndForth == 0);
}

TEST_CASE("an item's pins at its placements are labelled once, and crowd as one, never a count") {
    // One item pinned at three placements, and another item.
    Marks marks;
    marks.items.push_back({0, 0, std::nullopt, {}});
    for (const double x : {-0.6, 0.0, 0.6}) {
        marks.pins.push_back(
            {at(x, -0.3, 0), render::codePoints("Bolts"), 0, Tone::Caution, {}, 1.0f, 0});
    }
    pin(marks, at(0.0, 0.4, 0), "Plate", Tone::Note);
    LabelView view = flatView();
    view.viewport = {400, 200}; // a unit is 100 pixels
    const LabelLayout apart = layoutLabels(marks, view);
    const auto pinsOf = [](const LabelLayout& layout, u32 mark) {
        return std::count_if(layout.hits.begin(), layout.hits.end(),
                             [&](const LabelHit& h) { return !h.label && h.mark == mark; });
    };
    const auto labelsOf = [](const LabelLayout& layout, u32 mark) {
        return std::count_if(layout.hits.begin(), layout.hits.end(),
                             [&](const LabelHit& h) { return h.label && h.mark == mark; });
    };
    CHECK(pinsOf(apart, 0) == 3);
    CHECK(labelsOf(apart, 0) == 1); // beside the first, in order
    CHECK(labelsOf(apart, 1) == 1);
    checkClean(marks, view, apart);

    // Seen from far off, the three come within a crowd of each other: one pin, standing for three,
    // still labelled, and no count.
    LabelView far = view;
    far.camera.orthoHalfHeight = 40.0;
    const LabelLayout crowded = layoutLabels(marks, far);
    CHECK(std::count_if(crowded.hits.begin(), crowded.hits.end(),
                        [](const LabelHit& h) { return !h.label && h.mark == 0; }) <= 1);
    const auto bolts = std::find_if(crowded.hits.begin(), crowded.hits.end(),
                                    [](const LabelHit& h) { return !h.label; });
    REQUIRE(bolts != crowded.hits.end());
    // Everything crowds into one: the count counts the two items, and stands for all four pins.
    CHECK(bolts->count == 2);
    CHECK(bolts->pins == 4);
    checkClean(marks, far, crowded);

    // The three alone, crowded: one pin, labelled, standing for three.
    marks.pins.pop_back();
    marks.items.pop_back();
    const LabelLayout alone = layoutLabels(marks, far);
    REQUIRE(alone.hits.size() == 2);
    CHECK(alone.hits[0].count == 1);
    CHECK(alone.hits[0].pins == 3);
    CHECK(alone.hits[1].label);
    checkClean(marks, far, alone);
}

TEST_CASE(
    "500 pinned items at four sizes and three styles: none over another, all placed or counted") {
    const Marks marks = scatter(500, 100.0);
    struct Size {
        u32 width, height;
        nav::Insets insets;
    };
    const Size sizes[] = {{390, 844, {0, 60, 0, 90}},
                          {960, 700, {0, 0, 0, 0}},
                          {1440, 900, {318, 0, 0, 80}},
                          {2880, 1800, {636, 0, 0, 160}}};
    for (const Size& size : sizes) {
        for (const render::StyleName style :
             {render::StyleName::Illustration, render::StyleName::Blueprint,
              render::StyleName::Technical}) {
            CAPTURE(size.width);
            CAPTURE(int(style));
            LabelView view = looking(30, 35, 100.0, size.width, size.height);
            view.pixelsPerPoint = size.width >= 2880 ? 2.0f : 1.0f + float(size.width >= 960);
            view.style = style;
            view.insets = size.insets;
            const LabelLayout layout = layoutLabels(marks, view);
            checkClean(marks, view, layout);
            // Labels and counts, even on a phone, where most pins crowd.
            CHECK(std::count_if(layout.hits.begin(), layout.hits.end(),
                                [](const LabelHit& h) { return h.label; }) > 5);
            CHECK(std::any_of(layout.hits.begin(), layout.hits.end(),
                              [](const LabelHit& h) { return h.count > 1; }));
        }
    }
    // Leaders, somewhere: at the largest size, labels farther off take them.
    LabelView view = looking(30, 35, 100.0, 1440, 900);
    const LabelLayout layout = layoutLabels(marks, view);
    CHECK(std::any_of(layout.glyphs.begin(), layout.glyphs.end(),
                      [](const LabelGlyph& g) { return g.cell == kLabelLine; }));
}

TEST_CASE("an item shows as its disclosure says: before a focus, beside one, and when hovered") {
    // Three items, each pinned and labelled above a dimension of its own; the middle one's
    // disclosure changes, the last is the one focused.
    LabelView view = flatView();
    view.viewport = {400, 200}; // a unit is 100 pixels
    const auto marksWith = [](Show show) {
        Marks marks;
        for (u32 k = 0; k < 3; ++k) {
            const double x = -1.2 + 1.2 * k;
            marks.items.push_back({0, k, std::nullopt, k == 1 ? show : Show{}});
            marks.pins.push_back(
                {at(x, 0.4, 0), render::codePoints("Item"), k, Tone::Note, {}, 1.0f, 0});
            marks.texts.push_back({at(x - 0.4, -0.5, 0), at(x + 0.4, -0.5, 0),
                                   render::codePoints("8"), k, Tone::Note});
        }
        return marks;
    };
    struct Seen {
        long pins, labels;
        u32 values;
        bool operator==(const Seen&) const = default;
    };
    const auto seen = [](const LabelLayout& layout, u32 mark) {
        Seen out{0, 0, 0};
        for (const LabelHit& h : layout.hits) {
            if (h.mark == mark) {
                ++(h.label ? out.labels : out.pins);
            }
        }
        out.values = layout.values;
        return out;
    };
    const auto check = [&](Show show, u32 markFocus, u32 markHover, Seen middle) {
        const Marks marks = marksWith(show);
        view.markFocus = markFocus;
        view.markHover = markHover;
        const LabelLayout layout = layoutLabels(marks, view);
        CAPTURE(int(show.overview));
        CAPTURE(int(show.aside));
        CAPTURE(markFocus);
        CHECK(seen(layout, 1) == middle);
        CHECK(seen(layout, 0).pins == 1);
        CHECK(seen(layout, 0).labels == 1);
        checkClean(marks, view, layout);
    };
    // Nothing focused: its overview. Values: the other two's, and its own with everything.
    check({Overview::Everything, Aside::Faded}, 0, 0, {1, 1, 3});
    check({Overview::Label, Aside::Faded}, 0, 0, {1, 1, 2});
    check({Overview::Pin, Aside::Faded}, 0, 0, {1, 0, 2});
    check({Overview::Pin, Aside::Faded}, 0, 2, {1, 1, 2}); // the pointer on its pin: labelled
    // Another focused: its aside, never more than its overview.
    check({Overview::Everything, Aside::Faded}, 3, 0, {1, 1, 3});
    check({Overview::Label, Aside::Faded}, 3, 0, {1, 1, 2});
    check({Overview::Pin, Aside::Faded}, 3, 0, {1, 0, 2});
    check({Overview::Label, Aside::Pin}, 3, 0, {1, 0, 2});
    check({Overview::Everything, Aside::Pin}, 3, 0, {1, 0, 2});
    check({Overview::Everything, Aside::Nothing}, 3, 0, {0, 0, 2});
    // An item focused that has no marks: every other is aside.
    check({Overview::Everything, Aside::Nothing}, kMarkFocusElsewhere, 0, {0, 0, 2});
    // Focused itself: all of it, whatever it says.
    check({Overview::Pin, Aside::Nothing}, 2, 0, {1, 1, 3});
}

TEST_CASE("turning the view round, each label moves seldom, and never back and forth") {
    const Marks marks = scatter(60, 100.0, 11);
    LabelHistory history;
    std::vector<std::vector<std::pair<u32, u8>>> sides(marks.items.size()); // (frame, side)
    const auto labelled = [](const LabelLayout& layout) {
        return usize(std::count_if(layout.hits.begin(), layout.hits.end(),
                                   [](const LabelHit& h) { return h.label; }));
    };
    usize shown = 0, cold = 0;
    for (u32 degree = 0; degree <= 360; ++degree) {
        const LabelView view = looking(double(degree), 30, 100.0, 1280, 720);
        const LabelLayout layout = layoutLabels(marks, view, &history);
        if (degree % 45 == 0) {
            checkClean(marks, view, layout);
        }
        // Labels hide a while rather than move again at once, but most still show.
        shown += labelled(layout);
        cold += labelled(layoutLabels(marks, view));
        for (u32 m = 0; m < history.places.size(); ++m) {
            const u8 side = history.places[m].side;
            if (side != 0xFF && (sides[m].empty() || sides[m].back().second != side)) {
                sides[m].push_back({history.frame, side});
            }
        }
    }
    u32 most = 0;
    for (u32 m = 0; m < sides.size(); ++m) {
        CAPTURE(m);
        const auto& s = sides[m];
        most = std::max(most, u32(s.empty() ? 0 : s.size() - 1));
        CHECK(s.size() <= 5); // at most four moves
        for (usize k = 2; k < s.size(); ++k) {
            if (s[k].second == s[k - 2].second) {
                CHECK(s[k].first - s[k - 1].first >= 10);
            }
        }
    }
    MESSAGE("the most a label moved in a turn: " << most << "; labels shown " << shown << " of "
                                                 << cold << " in pictures");
    CHECK(double(shown) >= 0.6 * double(cold));
}

TEST_CASE("a label that has just moved hides rather than move again, and comes in from a leader") {
    Marks marks;
    pin(marks, at(0, 0, 0), "A", Tone::Note); // at 100, 50
    const LabelView view = flatView();
    const auto side = [&](LabelHistory& history, const LabelView& v) {
        const LabelLayout layout = layoutLabels(marks, v, &history);
        const bool shown = std::any_of(layout.hits.begin(), layout.hits.end(),
                                       [](const LabelHit& h) { return h.label; });
        return shown ? int(history.places[0].side) : -1;
    };
    // Out on a leader to the right since its first frame: it comes in beside its pin at once.
    LabelHistory history;
    history.places.assign(1, {});
    history.places[0].side = 8;
    CHECK(side(history, view) == 0);

    // Moved out there a frame ago: it stays out until it has rested, then comes in.
    history.frame = 40;
    history.places[0] = {.side = 8, .before = 0, .changed = 40, .head = 0};
    CHECK(side(history, view) == 8);
    history.frame = 40 + 89;
    CHECK(side(history, view) == 0);

    // Beside it, to the right, the clear area's edge comes over its place: having just moved, it
    // hides; rested, it moves to the left.
    LabelView narrow = view;
    narrow.insets.right = 80; // the clear area ends at 120
    history.frame = 200;
    history.places[0] = {.side = 0, .before = 1, .changed = 199, .head = 0};
    CHECK(side(history, narrow) == -1);
    CHECK(history.places[0].side == 0);
    history.frame = 199 + 90;
    CHECK(side(history, narrow) == 1);
    // And a picture, with no history, puts it on the left at once.
    const LabelLayout cold = layoutLabels(marks, narrow);
    CHECK(std::count_if(cold.hits.begin(), cold.hits.end(),
                        [](const LabelHit& h) { return h.label; }) == 1);
}

namespace {

bool sameRect(simd_float4 a, simd_float4 b) {
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

} // namespace

TEST_CASE("a detail view stands in the corner farthest from its spot, larger than the view") {
    // 1200 by 800 pixels, two units high: 400 pixels a unit. The square is 0.3 of 800 across,
    // 12 points (24 pixels) in from the edges.
    LabelView view;
    view.viewport = {1200, 800};
    view.pixelsPerPoint = 2.0f;
    DetailView detail;
    detail.at = {-1.0, 0.5, 0.0}; // 200 pixels across, 200 down
    detail.size = 0.2;
    std::optional<DetailPlacement> placed = placeDetail(detail, view);
    REQUIRE(placed);
    CHECK(sameRect(placed->rect, simd_make_float4(936, 536, 1176, 776))); // the bottom right
    CHECK(placed->magnification == doctest::Approx(3.0f));                // 240 / (0.2 × 400)
    CHECK(placed->spot.x == doctest::Approx(200.0f));
    CHECK(placed->spot.y == doctest::Approx(200.0f));
    CHECK(placed->ring == doctest::Approx(40.0f));
    CHECK(placed->letter == "A");
    CHECK(!placed->camera.perspective);
    CHECK(placed->camera.orthoHalfHeight == doctest::Approx(0.1));
    CHECK(simd_length(placed->camera.forward() - view.camera.forward()) < 1e-12);

    // A spot at the bottom right puts it top left; the cards' insets move it in.
    detail.at = {1.0, -0.5, 0.0};
    view.insets = {100, 50, 0, 0};
    placed = placeDetail(detail, view);
    REQUIRE(placed);
    CHECK(sameRect(placed->rect, simd_make_float4(124, 74, 349, 299))); // 0.3 of 750: 225
    // Where the cube keeps it out of that corner, the next farthest: the bottom left.
    view.keepOut[0] = simd_make_float4(100, 50, 200, 150);
    placed = placeDetail(detail, view);
    REQUIRE(placed);
    CHECK(sameRect(placed->rect, simd_make_float4(124, 551, 349, 776)));

    // None where the view shows the spot as large, it is behind the eye, or there is no room.
    view = {};
    view.viewport = {1200, 800};
    view.pixelsPerPoint = 2.0f;
    detail.size = 0.6; // 240 pixels already
    CHECK(!placeDetail(detail, view));
    detail.size = 0.2;
    view.camera.perspective = true;
    detail.at = {0.0, 0.0, 2.0};
    CHECK(!placeDetail(detail, view));
    view.camera.perspective = false;
    view.viewport = {400, 300}; // 90 pixels, under 96 points
    CHECK(!placeDetail(detail, view));
}

TEST_CASE("a detail view's square keeps pins out, and its frame, caption and ring are drawn") {
    LabelView view;
    view.viewport = {1200, 800};
    view.pixelsPerPoint = 2.0f;
    DetailView detail;
    detail.at = {-1.0, 0.5, 0.0};
    detail.size = 0.2;
    const std::optional<DetailPlacement> placed = placeDetail(detail, view);
    REQUIRE(placed);
    view.detail = &*placed;
    Marks marks;
    pin(marks, at(1.2, -0.7, 0), "Under it", Tone::Caution); // 1080 across, 680 down: inside
    pin(marks, at(0.0, 0.0, 0), "Clear", Tone::Note);
    const LabelLayout out = layoutLabels(marks, view);
    usize lines = 0, pins = 0;
    for (const LabelGlyph& glyph : out.glyphs) {
        lines += glyph.cell == kLabelLine ? 1 : 0;
        pins += glyph.cell >= kLabelShapeBase && glyph.cell != kLabelLine ? 1 : 0;
    }
    CHECK(lines == 64 + 4); // the ring's segments and the frame's sides
    CHECK(pins == 1);       // the one under the square is left out
    CHECK(out.missing == 0);
    for (const LabelHit& hit : out.hits) {
        CHECK(!(hit.rect.z > placed->rect.x && hit.rect.w > placed->rect.y));
    }
    // Without the detail view, both pins.
    view.detail = nullptr;
    usize before = 0;
    for (const LabelGlyph& glyph : layoutLabels(marks, view).glyphs) {
        before += glyph.cell >= kLabelShapeBase && glyph.cell != kLabelLine ? 1 : 0;
    }
    CHECK(before == 2);
    CHECK(out.glyphs.size() > 68);
}

TEST_CASE("labels, values and leaders keep clear of a detail view's ring and its letter") {
    // Brief 08 of the geometry linter: an item's detail view rings its own pin, and the ring ran
    // through the item's label. The ring is 40 pixels round (200, 200).
    LabelView view;
    view.viewport = {1200, 800};
    view.pixelsPerPoint = 2.0f;
    DetailView detail;
    detail.at = {-1.0, 0.5, 0.0};
    detail.size = 0.2;
    const std::optional<DetailPlacement> placed = placeDetail(detail, view);
    REQUIRE(placed);
    REQUIRE(placed->ring == doctest::Approx(40.0f));
    view.detail = &*placed;
    // A dimension across the spot, a pin on it and one beside it within the ring, and one just
    // outside it, at 48 pixels.
    Marks marks = dimension(at(-1.1, 0.5, 0), at(-0.9, 0.5, 0), "5.00");
    pin(marks, at(-1.0, 0.5, 0), "gap", Tone::Caution);
    pin(marks, at(-0.94, 0.47, 0), "edge", Tone::Note);
    pin(marks, at(-1.12, 0.5, 0), "outside it", Tone::Note);
    const LabelLayout out = layoutLabels(marks, view);
    const LayoutProblems problems = checkLayout(marks, view, out);
    CHECK(problems.clean());
    CHECK(problems.values == 1);
    CHECK(problems.labels == 3);
    // Every label and value clear of the ring's line, its ink and halo, by a margin.
    const float inner = 40.0f - 3.2f, outer = 40.0f + 3.2f;
    std::vector<simd_float4> boxes = out.valueBoxes;
    for (const LabelHit& hit : out.hits) {
        if (hit.label) {
            boxes.push_back(hit.rect);
        }
    }
    for (const simd_float4& r : boxes) {
        const float nx = std::clamp(200.0f, r.x, r.z) - 200.0f,
                    ny = std::clamp(200.0f, r.y, r.w) - 200.0f;
        const float fx = std::max(std::abs(r.x - 200.0f), std::abs(r.z - 200.0f)),
                    fy = std::max(std::abs(r.y - 200.0f), std::abs(r.w - 200.0f));
        const bool clear =
            std::sqrt(nx * nx + ny * ny) >= outer || std::sqrt(fx * fx + fy * fy) <= inner;
        CHECK(clear);
    }
    // The check sees a label laid on the ring.
    LabelLayout onRing = out;
    for (LabelHit& hit : onRing.hits) {
        if (hit.label) {
            hit.rect = simd_make_float4(230, 190, 260, 210);
            break;
        }
    }
    CHECK(checkLayout(marks, view, onRing).outside > 0);
}

TEST_CASE("a picture's layout, with no history, is the same each time") {
    const Marks marks = scatter(200, 100.0);
    const LabelView view = looking(20, 40, 100.0, 1280, 720);
    const LabelLayout a = layoutLabels(marks, view), b = layoutLabels(marks, view);
    CHECK(a == b);
    REQUIRE(a.hits.size() == b.hits.size());
    for (usize k = 0; k < a.hits.size(); ++k) {
        CHECK(std::memcmp(&a.hits[k].rect, &b.hits[k].rect, sizeof(simd_float4)) == 0);
    }
    // A history makes the first layout the same as a cold one.
    LabelHistory history;
    CHECK(layoutLabels(marks, view, &history) == a);
}

TEST_CASE("a layout comes out the same, byte for byte, natively and in WebAssembly") {
    // An oblique view in perspective, of pins, labels, counts, leaders and values at many angles:
    // their glyphs hashed, and the hash the same in either build. The camera is projected by the
    // layout itself, as nav::Camera isn't built the same in both.
    LabelView view;
    view.viewport = {1280, 720};
    view.pixelsPerPoint = 2.0f;
    view.camera.perspective = true;
    // A pose given exactly, not worked out, so the test's own arithmetic can't differ.
    view.camera.position = at(138, 40, 42); // about 150 from the origin, facing it
    view.camera.orientation = simd_quaternion(0.36, 0.48, 0.64, 0.48);
    Marks marks = scatter(120, 60.0, 3);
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
    CHECK(layout.glyphs.size() > 250);
    CHECK(std::any_of(layout.glyphs.begin(), layout.glyphs.end(),
                      [](const LabelGlyph& g) { return g.cell == kLabelLine; }));
    CHECK(std::any_of(layout.glyphs.begin(), layout.glyphs.end(),
                      [](const LabelGlyph& g) { return g.cell == kLabelCircle; }));
    CHECK(layoutLabels(marks, view) == layout);
    u64 hash = 0xCBF29CE484222325ull;
    const auto* bytes = reinterpret_cast<const u8*>(layout.glyphs.data());
    for (usize i = 0; i < layout.glyphs.size() * sizeof(LabelGlyph); ++i) {
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    }
    CAPTURE(layout.glyphs.size());
    // Values crowded by pins step past one; those with nowhere at all are counted, not drawn.
    CHECK(layout.values + layout.crowded == 24);
    CHECK(layout.values > 0);
    CHECK(hash == 0x067A4B80E3414795ull);
}

TEST_CASE("the layout check finds what is wrong, and the turn measures steadiness") {
    const Marks marks = scatter(40, 100.0, 5);
    const LabelView view = looking(30, 30, 100.0, 1280, 720);
    const LabelLayout layout = layoutLabels(marks, view);
    const LayoutProblems clean = checkLayout(marks, view, layout);
    CHECK(clean.clean());
    CHECK(clean.labels > 0);
    CHECK(clean.pins + clean.counts > 0);
    // The same layout hashes the same; a label changed, differently.
    CHECK(checkLayout(marks, view, layoutLabels(marks, view)).hash == clean.hash);
    Marks renamed = marks;
    renamed.pins[3].label.push_back(U'!');
    CHECK(checkLayout(renamed, view, layoutLabels(renamed, view)).hash != clean.hash);

    // Two things laid over each other, and every pin left out.
    LabelLayout wrong = layout;
    wrong.hits.push_back(wrong.hits.front());
    CHECK(checkLayout(marks, view, wrong).overlaps >= 1);
    const LayoutProblems empty = checkLayout(marks, view, LabelLayout{});
    CHECK(empty.missing > 0);
    CHECK_FALSE(empty.clean());
    // A label beyond the clear area.
    LabelView covered = view;
    covered.insets.left = 1000.0;
    CHECK(checkLayout(marks, covered, layout).outside > 0);

    const Steadiness steadiness = checkSteadiness(marks, view);
    CHECK(steadiness.frames == 360);
    CHECK(steadiness.steady());
    CHECK(steadiness.unclean == 0);
    CHECK(layoutProblemsJson(clean, &steadiness).starts_with("{\"labels\": "));
}

TEST_CASE("the layout check finds a drawing's dimension's arrows crossing, and its value inside") {
    const LabelView view = flatView();
    // 50 pixels on screen, 25 points: room for two arrows. Five pixels: none.
    CHECK(checkLayout(drawnDimension(at(-0.5, 0, 0), at(0.5, 0, 0), 10.0f), view,
                      layoutLabels(drawnDimension(at(-0.5, 0, 0), at(0.5, 0, 0), 10.0f), view))
              .crossedArrows == 0);
    const Marks tight = drawnDimension(at(-0.05, 0, 0), at(0.05, 0, 0), 10.0f);
    CHECK(checkLayout(tight, view, layoutLabels(tight, view)).crossedArrows == 1);
    // The kit's own dimensions are drawn as they always were, and not held to it.
    const Marks kit = dimension(at(-0.05, 0, 0), at(0.05, 0, 0), "40");
    CHECK(checkLayout(kit, view, layoutLabels(kit, view)).crossedArrows == 0);

    // Its line 20 pixels above its points, at 30 down: its value above it is outside; below it,
    // between the line and the points, inside.
    const Marks marks = drawnDimension(at(-0.5, 0, 0), at(0.5, 0, 0), 10.0f);
    LabelLayout layout;
    layout.valueTexts = {0};
    layout.valueInks = {simd_make_float4(90, 15, 110, 22)};
    CHECK(checkLayout(marks, view, layout).valuesInside == 0);
    layout.valueInks = {simd_make_float4(90, 36, 110, 43)};
    CHECK(checkLayout(marks, view, layout).valuesInside == 1);
    CHECK(layoutProblemsJson(checkLayout(marks, view, layout), nullptr)
              .find("\"crossedArrows\": 0, \"valuesInside\": 1") != std::string::npos);
}

TEST_CASE("the ink check finds values and labels over a line, and values over the outline") {
    // Ten by six pixels: a part (ids 1 and 2, one part) on the left five columns, the sheet on the
    // right; another part (id 7) in the bottom row's left two; a stroke down column 8.
    const u32 width = 10, height = 6, stroke = kMarkIdBase + 3;
    std::vector<u32> ids(width * height, 0);
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            ids[y * width + x] = x == 8 ? stroke : x < 5 ? (y == 5 && x < 2 ? 7u : 1u + x % 2) : 0u;
        }
    }
    const auto partOf = [](u32 id) { return id == 7 ? 2u : 1u; };
    InkBoxes boxes;
    boxes.values = {simd_make_float4(0, 0, 4, 3),    // on the part: clear
                    simd_make_float4(3, 0, 7, 3),    // across its edge with the sheet
                    simd_make_float4(6, 0, 9.5f, 3), // over the stroke
                    simd_make_float4(0, 3, 4, 6)};   // across two parts
    boxes.labels = {simd_make_float4(6, 3, 10, 6), simd_make_float4(5, 3, 7.9f, 6)};
    const InkProblems found = checkInk(boxes, ids, width, height, partOf);
    CHECK(found.valuesOverOutline == 2);
    CHECK(found.valuesOverStrokes == 1);
    CHECK(found.labelsOverStrokes == 1);
    CHECK(withInkProblems("{\"labels\": 0}", found) ==
          "{\"labels\": 0, \"valuesOverStrokes\": 1, \"labelsOverStrokes\": 1, "
          "\"valuesOverOutline\": 2}");
    // Too few ids for the picture: nothing found.
    CHECK(checkInk(boxes, std::span(ids).first(10), width, height, partOf).valuesOverStrokes == 0);
}

TEST_CASE("labels keep clear of a drawing's dimension's lines") {
    const LabelView view = flatView();
    // A pin 25 pixels down, its label to its right where nothing is near; then a drawing's upright
    // dimension standing 5 points off its points to the left, its line through where the label
    // was, and its value well below it.
    Marks marks;
    pin(marks, at(0, 0.5, 0), "Check", Tone::Note);
    const LabelLayout alone = layoutLabels(marks, view);
    const auto labelOf = [](const LabelLayout& layout) {
        const auto hit = std::find_if(layout.hits.begin(), layout.hits.end(),
                                      [](const LabelHit& h) { return h.label; });
        return hit != layout.hits.end() ? std::optional(hit->rect) : std::nullopt;
    };
    REQUIRE(labelOf(alone));
    const simd_float4 was = *labelOf(alone);
    const double x = (was.x + was.z) / 2 / 50.0 - 2.0 + 0.1; // just right of the label's middle
    marks.texts.push_back({at(x, -0.9, 0), at(x, 0.6, 0), render::codePoints("16"), 1, Tone::Note});
    marks.items.push_back({kDrawnLayer, 0, std::nullopt, {}});
    const float line = float((x + 2.0) * 50.0) - 10.0f; // the line, 5 points to the left
    marks.texts[0].offset = 5.0f;
    const LabelLayout kept = layoutLabels(marks, view);
    const std::optional<simd_float4> now = labelOf(kept);
    CHECK((!now || now->z <= line || now->x >= line));
    CHECK(checkLayout(marks, view, kept).clean());
}

TEST_CASE(
    "a drawing's fixed text is set where it was put, in its colour, and the rest keep clear") {
    LabelView view = flatView();
    const float em = kLabelPoints * 2.0f;
    Marks marks;
    marks.items.push_back({0, 0, std::nullopt, Show{}});           // the kit's
    marks.items.push_back({kDrawnLayer, 0, std::nullopt, Show{}}); // a drawing's
    marks.items.push_back({kDrawnLayer, 1, std::nullopt, Show{}});
    MarkLabel fixed;
    fixed.at = at(50, 25, 0); // points: the view's middle
    fixed.text = render::codePoints("AB");
    fixed.mark = 1;
    fixed.color = 0xFF0000FFu;
    fixed.onView = true;
    marks.labels.push_back(fixed);

    LabelLayout laid = layoutLabels(marks, view);
    REQUIRE(laid.glyphs.size() == 2);
    CHECK(middleOf(laid.glyphs).x == doctest::Approx(100.0f).epsilon(1e-4));
    CHECK(middleOf(laid.glyphs).y == doctest::Approx(50.0f).epsilon(1e-4));
    CHECK(laid.glyphs[0].ink == 0xFF0000FFu);
    REQUIRE(laid.hits.size() == 1);
    CHECK(laid.hits[0].mark == 1);
    CHECK(laid.hits[0].label);

    // Its start at the point, moved by its offset; at half opacity; the kit's focus leaves it be.
    marks.labels[0].align = 0;
    marks.labels[0].offset = {10, 0};
    marks.labels[0].opacity = 0.5f;
    view.markFocus = 1; // the kit's item
    laid = layoutLabels(marks, view);
    REQUIRE(laid.glyphs.size() == 2);
    const float halfWidth = 0.6f * em; // two characters
    CHECK(middleOf(laid.glyphs).x == doctest::Approx(120.0f + halfWidth).epsilon(1e-4));
    CHECK((laid.glyphs[0].ink >> 24) == 0x80u);

    // In the model: where its point is drawn, here its start 12 points right of it. A pin at the
    // point sets its label clear of it.
    marks.labels[0] = fixed;
    marks.labels[0].at = at(0, 0, 0);
    marks.labels[0].onView = false;
    marks.labels[0].align = 0;
    marks.labels[0].offset = {12, 0};
    view.markFocus = 0;
    MarkPin pin;
    pin.anchor = at(0, 0, 0);
    pin.label = render::codePoints("Pin");
    pin.mark = 2;
    marks.pins.push_back(pin);
    laid = layoutLabels(marks, view);
    const LabelHit* text = nullptr;
    const LabelHit* pinLabel = nullptr;
    for (const LabelHit& hit : laid.hits) {
        if (hit.mark == 1) {
            text = &hit;
        } else if (hit.mark == 2 && hit.label) {
            pinLabel = &hit;
        }
    }
    REQUIRE(text != nullptr);
    CHECK(text->fixed);
    CHECK(text->rect.x > 100.0f);
    REQUIRE(pinLabel != nullptr);
    const simd_float4 a = text->rect, b = pinLabel->rect;
    CHECK((a.z <= b.x || b.z <= a.x || a.w <= b.y || b.w <= a.y));
    CHECK(checkLayout(marks, view, laid).clean());

    // Over the point, the pin is left out, with its label, as one under the cube is.
    marks.labels[0].align = 1;
    marks.labels[0].offset = {0, 0};
    laid = layoutLabels(marks, view);
    CHECK(std::none_of(laid.hits.begin(), laid.hits.end(),
                       [](const LabelHit& hit) { return hit.mark == 2; }));
    CHECK(checkLayout(marks, view, laid).clean());
}

TEST_CASE("a count whose disc would touch a drawing's fixed text is left out; text off the view is "
          "outside") {
    LabelView view = flatView();
    view.viewport = {400, 200}; // a hundred pixels a unit, the origin at (200, 100)
    Marks marks;
    marks.items.push_back({kDrawnLayer, 0, std::nullopt, Show{}}); // the text's
    for (u32 i = 1; i <= 3; ++i) {
        marks.items.push_back({kDrawnLayer, i, std::nullopt, Show{}});
    }
    MarkLabel key;
    key.at = at(100, 50, 0); // points: the middle, over the origin
    key.text = render::codePoints("KEY");
    key.onView = true;
    marks.labels.push_back(key);
    // One pin under it; two 25 pixels above, each clear of it, crowding into a count whose disc,
    // wider, would touch it.
    for (const auto& [x, y, mark] : {std::tuple{0.0, 0.0, 1u}, {0.0, 0.25, 2u}, {0.02, 0.25, 3u}}) {
        MarkPin pin;
        pin.anchor = at(x, y, 0);
        pin.mark = mark;
        marks.pins.push_back(pin);
    }
    const LabelLayout laid = layoutLabels(marks, view);
    REQUIRE(laid.hits.size() == 1); // the text alone
    CHECK(laid.hits[0].fixed);
    CHECK(laid.underText == 2);
    const LayoutProblems problems = checkLayout(marks, view, laid);
    CHECK(problems.clean());
    CHECK(problems.missing == 0);

    // Put wholly off the view, it is not drawn, and is outside; the pins come back.
    marks.labels[0].at = at(300, 50, 0);
    const LabelLayout off = layoutLabels(marks, view);
    CHECK(off.offView == 1);
    CHECK(off.underText == 0);
    CHECK(std::none_of(off.hits.begin(), off.hits.end(),
                       [](const LabelHit& hit) { return hit.fixed; }));
    CHECK(checkLayout(marks, view, off).outside == 1);
}

// The time ADR 0023, decision 6, gives for labels that follow the camera: 50,000 pins laid out each
// frame as the view turns a degree a frame, with the history a live view keeps. Measured, not
// checked, so it is skipped unless asked for, in a release build:
//   geo_tests --no-skip --test-case="the label layout's time*"
TEST_CASE("the label layout's time, at 5,000 and 50,000 pins, as the view turns" *
          doctest::skip()) {
    for (const u32 count : {5000u, 50000u}) {
        const Marks marks = scatter(count, 1000.0);
        LabelHistory history;
        std::vector<double> times;
        for (u32 frame = 0; frame < 120; ++frame) {
            const LabelView view = looking(double(frame), 25, 1000.0, 1440, 900);
            const auto from = std::chrono::steady_clock::now();
            const LabelLayout layout = layoutLabels(marks, view, &history);
            times.push_back(
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from)
                    .count());
            CHECK_FALSE(layout.hits.empty());
        }
        std::sort(times.begin(), times.end());
        MESSAGE(count << " pins: median " << times[times.size() / 2] << " ms, 90th percentile "
                      << times[times.size() * 9 / 10] << " ms, most " << times.back() << " ms");
    }
}
