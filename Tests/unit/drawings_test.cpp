// Extensions' drawings (ADR 0023, decision 2, "Drawing"; annotate/drawings.h): draw.set's params
// read with a common look and items' own over it, what can't be drawn skipped and said, limits
// refusing the whole, and the items built into marks with their explicit looks, after the kit's.
#include "annotate/check.h"
#include "annotate/drawings.h"
#include "base/fmt.h"
#include "render/colour_maps.h"
#include "render/labels.h"

#include <doctest/doctest.h>

#include <cmath>
#include <numbers>
#include <span>
#include <string>
#include <vector>

using namespace geo;
using namespace geo::annotate;

namespace {

Drawing read(const std::string& text) {
    Drawing drawing;
    std::string error;
    REQUIRE_MESSAGE(readDrawing(text, drawing, error), error);
    return drawing;
}

std::string refusal(const std::string& text, const DrawingLimits& limits = {}) {
    Drawing drawing;
    std::string error;
    CHECK_FALSE(readDrawing(text, drawing, error, limits));
    return error;
}

u32 strokeOf(const MarkSegment& s) {
    return (s.flags >> kMarkStrokeShift) & 0x7u;
}

} // namespace

TEST_CASE("a drawing's look is every item's, under the item's own, wherever it is written") {
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "width": 3},
        {"kind": "point", "at": [0, 0, 0], "shape": "cross", "tone": "critical"},
        {"kind": "line", "points": [[0, 0, 0], [0, 1, 0]], "pattern": "solid", "colour": "#00000080"},
        {"kind": "text", "at": [10, 20], "anchor": "view", "text": "Hi", "align": "start",
         "offset": [2, -3], "size": 14},
        {"kind": "text", "at": [0, 0, 1], "text": "Pin", "layout": "service"}],
      "look": {"color": "#336699", "width": 2, "pattern": [4], "opacity": 0.5, "hidden": "faint",
               "lift": 2}})");
    CHECK(drawing.id == "d");
    REQUIRE(drawing.items.size() == 5);
    CHECK(drawing.skipped.empty());

    const DrawItem& line = drawing.items[0];
    CHECK(line.kind == DrawItem::Kind::Line);
    CHECK(line.look.color == 0xFF996633u);
    CHECK(line.look.width == 3.0f);
    CHECK(line.look.dashes == std::vector<float>{4, 4}); // an odd list repeats
    CHECK(line.look.opacity == 0.5f);
    CHECK(line.look.hidden == kHiddenFaint);
    CHECK(line.look.lift == 2.0f);

    // A tone of its own takes the place of the drawing's colour.
    const DrawItem& cross = drawing.items[1];
    CHECK(cross.shape == DrawItem::Shape::Cross);
    CHECK_FALSE(cross.look.color.has_value());
    CHECK(cross.look.tone == Tone::Critical);
    // Solid, over the drawing's dashes; its own colour, its alpha kept.
    CHECK(drawing.items[2].look.dashes.empty());
    CHECK(drawing.items[2].look.color == 0x80000000u);

    const DrawItem& fixed = drawing.items[3];
    CHECK(fixed.look.onView);
    CHECK(fixed.points[0][0] == 10.0);
    CHECK(fixed.align == DrawItem::Align::Start);
    CHECK(fixed.offset == std::array<float, 2>{2, -3});
    CHECK(fixed.size == 14.0f);
    CHECK_FALSE(fixed.service);
    CHECK(drawing.items[4].service);
}

TEST_CASE("an item that can't be drawn is skipped in its place, and said; the rest are drawn") {
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "line", "points": [[0, 0, 0]]},
        {"kind": "point", "at": [0, 0, 0], "color": "red"},
        {"kind": "wave", "at": [0, 0, 0]},
        {"kind": "point", "at": [1, 2]},
        {"kind": "text", "at": [0, 0, 0], "text": "Here", "layout": "service", "anchor": "view"},
        {"kind": "point", "at": [0, 0, 0], "anchor": "view", "frame": {"names": ["a"]}},
        {"kind": "line", "points": [[0, 0, 0], [1e10, 0, 0]]},
        "nothing",
        {"kind": "point", "at": [0, 0, 0]},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1], "triangles": [0, 1, 2]},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2, 0]},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 1.5]},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 9]},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "triangles": [0, 1, 2]},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [2, 1, 0]},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "offset": [0, 8]},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "pattern": [4, 2, 1, 2, 1]},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "pattern": [4, 2, 1]}]})");
    REQUIRE(drawing.items.size() == 18);
    CHECK(drawing.skipped ==
          std::vector<std::string>{
              "Item 0: a line has two points or more.",
              "Item 1: its colour is not \"#rrggbb\" or \"#rrggbbaa\".",
              "Item 2: its kind, wave, is not line, point, text, mesh, legend or dimension.",
              "Item 3: a point in the model is three numbers; two are for the view.",
              "Item 4: the label service lays out text in the model, not on the view.",
              "Item 5: one on the view has no frame.",
              "Item 6: a point is not two or three numbers within a thousand kilometres.",
              "Item 7: it is not an object.",
              "Item 9: its positions are not three numbers a point.",
              "Item 10: a mesh has three positions or more, and three indices a triangle.",
              "Item 11: its triangles are not indices into its positions.",
              "Item 12: a triangle's index is past its positions.",
              "Item 13: a line has no triangles.",
              "Item 15: a line's offset is one number, in points, how far it stands off.",
              "Item 16: its pattern is not a pattern's name, or a dash list in points of 2, 4, 6 "
              "or 8 lengths, or 1 or 3, which repeat.",
          });
    CHECK(drawing.items[17].look.dashes == std::vector<float>{4, 2, 1, 4, 2, 1});
    // Kept in their places as nothing, so the items' numbers stay the drawing's.
    CHECK(drawing.items[0].points.empty());
    CHECK(drawing.items[8].points.size() == 1);
    const DrawItem& mesh = drawing.items[14];
    CHECK(mesh.kind == DrawItem::Kind::Mesh);
    CHECK(mesh.points.size() == 3);
    CHECK(mesh.points[1] == Point{1, 0, 0});
    CHECK(mesh.triangles == std::vector<u32>{2, 1, 0});
}

TEST_CASE("a dimension has from and to in the model; an offset is a line's or a dimension's") {
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "dimension", "from": [0, 0, 0]},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "points": [[0, 0, 0]]},
        {"kind": "dimension", "from": [0, 0], "to": [1, 0], "anchor": "view"},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "offset": [0, 8]},
        {"kind": "dimension", "from": [0, 0, 0], "to": "far"},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "from": [0, 0, 0]},
        {"kind": "point", "at": [0, 0, 0], "offset": 3},
        {"kind": "text", "at": [0, 0, 0], "text": "A", "offset": 3},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "offset": 2000},
        {"kind": "dimension", "from": [0, 0, 0], "to": [3, 4, 0], "offset": -12.5,
         "text": "5 m", "size": 14},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "offset": 6}]})");
    REQUIRE(drawing.items.size() == 11);
    CHECK(drawing.skipped ==
          std::vector<std::string>{
              "Item 0: a dimension has from and to, and no other points.",
              "Item 1: a dimension has from and to, and no other points.",
              "Item 2: a dimension is drawn in the model, not on the view.",
              "Item 3: a dimension's offset is one number, in points, how far it stands off.",
              "Item 4: its to is not two or three numbers within a thousand kilometres.",
              "Item 5: a line has no from; a dimension has.",
              "Item 6: a point has no offset.",
              "Item 7: a text's offset is two numbers, in points, right and down.",
              "Item 8: its offset is not a number of points within 1,000.",
          });
    const DrawItem& dimension = drawing.items[9];
    CHECK(dimension.kind == DrawItem::Kind::Dimension);
    CHECK(dimension.points == std::vector<Point>{{0, 0, 0}, {3, 4, 0}});
    CHECK(dimension.standOff == -12.5f);
    CHECK(dimension.text == "5 m");
    CHECK(drawing.items[10].standOff == 6.0f);
}

TEST_CASE("a line may have an arrow at its start, its end or both, as a dimension's are drawn") {
    const scene::Scene scene;
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "arrows": "middle"},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0], [1, 1, 0]], "closed": true,
         "arrows": "end"},
        {"kind": "point", "at": [0, 0, 0], "arrows": "both"},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "arrows": 2},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0], [1, 0, 0], [1, 2, 0]], "arrows": "start",
         "offset": 4},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0], [1, 0, 0], [1, 2, 0]], "arrows": "end"},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0], [1, 2, 0]], "arrows": "both"}]})");
    REQUIRE(drawing.items.size() == 7);
    CHECK(drawing.skipped == std::vector<std::string>{
                                 "Item 0: its arrows are not start, end or both.",
                                 "Item 1: a closed line has no ends for arrows.",
                                 "Item 2: a point has no arrows; a line has.",
                                 "Item 3: its arrows are not start, end or both.",
                             });
    Drawings drawings;
    drawings.set("c1", drawing, scene);
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    // Each arrow two strokes, its tip at the line's end, pointing out of it, from the nearest
    // point that isn't the end; standing off with the line; never drawn outside, as a short
    // dimension's are.
    const auto arrowsOf = [&](u32 mark) {
        std::vector<const MarkSegment*> out;
        for (const MarkSegment& s : marks.segments) {
            if (s.mark == mark && strokeOf(s) == kStrokeArrow) {
                out.push_back(&s);
                CHECK((s.flags & kMarkDimension) == 0);
            }
        }
        return out;
    };
    const std::vector<const MarkSegment*> start = arrowsOf(0), end = arrowsOf(1),
                                          both = arrowsOf(2);
    REQUIRE(start.size() == 2);
    CHECK(start[0]->a.x == 0.0f);
    CHECK(start[0]->b.x == 1.0f);
    CHECK((start[1]->flags & kMarkSecond) != 0);
    CHECK(((start[0]->flags & kMarkStandMask) >> kMarkStandShift) == kStandLine);
    REQUIRE(end.size() == 2);
    CHECK(end[0]->a.y == 2.0f);
    CHECK(end[0]->b.x == 1.0f);
    CHECK(end[0]->b.y == 0.0f);
    REQUIRE(both.size() == 4);
    CHECK(both[0]->a.x == 0.0f);
    CHECK(both[2]->a.y == 2.0f);
}

TEST_CASE("a dimension's side is a direction in the model, to one side of its line") {
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "side": [0, 0, 0]},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "side": [0, 1]},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "side": [0, "up", 0]},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "side": [-2, 0.01, 0]},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "side": [0, 1, 0]},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "side": [1, 0.02, 0],
         "offset": 8},
        {"kind": "dimension", "from": [0, 0, 0], "to": [0, 0, 0], "side": [0, 0, 5]}]})");
    REQUIRE(drawing.items.size() == 7);
    CHECK(drawing.skipped == std::vector<std::string>{
                                 "Item 0: its side is not three numbers, a direction in the model.",
                                 "Item 1: its side is not three numbers, a direction in the model.",
                                 "Item 2: its side is not three numbers, a direction in the model.",
                                 "Item 3: its side runs along its line, not to one side of it.",
                                 "Item 4: a line has no side; a dimension has.",
                             });
    // Just over a degree off its line; and either way from a line with no length.
    CHECK(drawing.items[5].side == Point{1, 0.02, 0});
    CHECK(drawing.items[6].side == Point{0, 0, 5});
    CHECK_FALSE(read(R"({"id": "d", "items": [{"kind": "dimension", "from": [0, 0, 0],
        "to": [1, 0, 0]}]})")
                    .items[0]
                    .side);
}

TEST_CASE("a dimension's side goes to the shaders with each placement, and to its value") {
    const scene::Scene scene;
    Drawings drawings;
    drawings.set("c1", read(R"({"id": "d", "items": [
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "side": [0, -3, 4],
         "offset": 6, "pattern": "dashed"},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "offset": 6}]})"),
                 scene);
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    // Its dashes and its side, a unit, in a record of its own; the other has none.
    REQUIRE(marks.patterns.size() == 1);
    const MarkPattern& record = marks.patterns[0];
    CHECK(record.period > 0.0f);
    const auto snorm = [](u32 word, u32 half) {
        return float(i16(u16(word >> (16 * half)))) / 32767.0f;
    };
    CHECK(snorm(record.sideXY, 0) == doctest::Approx(0.0f));
    CHECK(snorm(record.sideXY, 1) == doctest::Approx(-0.6f).epsilon(1e-4));
    CHECK(snorm(record.sideZ, 0) == doctest::Approx(0.8f).epsilon(1e-4));
    CHECK(snorm(record.sideZ, 1) == 1.0f);
    for (const MarkSegment& s : marks.segments) {
        CHECK((s.look & kMarkPatternMask) == (s.mark == 0 ? 1u : 0u));
    }
    REQUIRE(marks.texts.size() == 2);
    CHECK(marks.texts[0].side.y == doctest::Approx(-0.6));
    CHECK(marks.texts[0].side.z == doctest::Approx(0.8));
    CHECK(simd_length(marks.texts[1].side) == 0.0);
}

TEST_CASE("a dimension builds its line, arrows and extension lines standing off, and its value") {
    const scene::Scene scene;
    Drawings drawings;
    drawings.set("c1", read(R"({"id": "d", "items": [
        {"kind": "dimension", "from": [0, 0, 0], "to": [3, 4, 0], "offset": 12, "color": "#0000ff"},
        {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": "Gap", "size": 14,
         "tone": "caution"},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0], [1, 1, 0]], "offset": -2.25}]})"),
                 scene);
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    REQUIRE(items.size() == 3);
    const auto stand = [](const MarkSegment& s) {
        return (s.flags & kMarkStandMask) >> kMarkStandShift;
    };
    const auto offset = [](const MarkSegment& s) {
        return float(i32(s.flags) >> kMarkOffsetShift) / 4.0f;
    };

    // Standing 12 points off: its line, two arrows of two strokes, and an extension line from
    // each point, each in its own colour.
    std::vector<const MarkSegment*> first;
    for (const MarkSegment& s : marks.segments) {
        if (s.mark == 0) {
            first.push_back(&s);
        }
    }
    REQUIRE(first.size() == 7);
    CHECK(strokeOf(*first[0]) == kStrokeLine);
    CHECK(stand(*first[0]) == kStandLine);
    CHECK(offset(*first[0]) == 12.0f);
    for (usize k = 1; k < 5; ++k) {
        CHECK(strokeOf(*first[k]) == kStrokeArrow);
        CHECK(stand(*first[k]) == kStandLine);
    }
    // Its line and arrows, drawn outside where its line is too short for them; its extension
    // lines, not.
    for (usize k = 0; k < 7; ++k) {
        CHECK(((first[k]->flags & kMarkDimension) != 0) == (k < 5));
    }
    CHECK(first[1]->a.x == 0.0f);
    CHECK(first[3]->a.x == 3.0f);
    CHECK((first[2]->flags & kMarkSecond) != 0);
    CHECK(stand(*first[5]) == kStandFromA);
    CHECK(stand(*first[6]) == kStandFromB);
    CHECK(offset(*first[6]) == 12.0f);
    for (const MarkSegment* s : first) {
        CHECK((s->flags & kMarkOwn) != 0);
        CHECK(s->color == 0xFFFF0000u);
    }

    // Its value: its length, set by the label service from its line, standing off with it.
    REQUIRE(marks.texts.size() == 2);
    CHECK(marks.texts[0].text == render::codePoints("5"));
    CHECK(marks.texts[0].mark == 0);
    CHECK(marks.texts[0].offset == 12.0f);
    CHECK(marks.texts[0].color == 0xFFFF0000u);
    CHECK(marks.texts[0].outside);
    CHECK(marks.pins.empty());
    // Its own text, its own size and tone; on its points, no extension lines.
    CHECK(marks.texts[1].text == render::codePoints("Gap"));
    CHECK(marks.texts[1].size == 14.0f);
    CHECK(marks.texts[1].tone == Tone::Caution);
    CHECK_FALSE(marks.texts[1].color.has_value());
    usize second = 0;
    for (const MarkSegment& s : marks.segments) {
        if (s.mark == 1) {
            ++second;
            CHECK(offset(s) == 0.0f);
        }
    }
    CHECK(second == 5);

    // A line standing off: each of its strokes, by its offset, the other way.
    usize line = 0;
    for (const MarkSegment& s : marks.segments) {
        if (s.mark == 2) {
            ++line;
            CHECK(stand(s) == kStandLine);
            CHECK(offset(s) == -2.25f);
        }
    }
    CHECK(line == 2);
}

TEST_CASE("a drawing without an id or items, or past a limit, is refused whole") {
    CHECK(refusal(R"([])") == "A drawing is a JSON object.");
    CHECK(refusal(R"({"items": []})") == "The drawing has no id.");
    CHECK(refusal(R"({"id": "d"})") == "The drawing has no items.");
    CHECK(refusal(R"({"id": "a b", "items": []})") ==
          "The drawing's id is not 1 to 64 letters, digits and . _ : -.");
    CHECK(refusal(R"({"id": "d", "items": {}})") == "The drawing's items are not a list.");
    CHECK(refusal(R"({"id": "d", "items": [], "look": {"width": -1}})") ==
          "The drawing's look: its width is not above 0 and at most 100 points.");
    CHECK(refusal(R"({"id": "d", "items": []} [])") == "There is more after the drawing.");

    DrawingLimits small;
    small.items = 2;
    small.points = 3;
    small.texts = 1;
    const std::string point = R"({"kind": "point", "at": [0, 0, 0]})";
    CHECK(refusal(R"({"id": "d", "items": [)" + point + "," + point + "," + point + "]}", small) ==
          "The drawing has more than 2 items.");
    CHECK(refusal(R"({"id": "d", "items": [{"kind": "line", "points": [[0,0,0],[1,0,0],[2,0,0],
        [3,0,0]]}]})",
                  small) == "The drawing's items have more than 3 points.");
    CHECK(refusal(R"({"id": "d", "items": [{"kind": "text", "at": [0,0,0], "text": "a"},
        {"kind": "text", "at": [0,0,0], "text": "b"}]})",
                  small) == "The drawing has more than 1 texts.");
    small.triangles = 1;
    CHECK(refusal(R"({"id": "d", "items": [{"kind": "mesh", "positions": [0,0,0, 1,0,0, 0,1,0],
        "triangles": [0, 1, 2, 2, 1, 0]}]})",
                  small) == "The drawing's meshes have more than 1 triangles.");
    small = {};
    small.bytes = 16;
    CHECK(refusal(R"({"id": "d", "items": []})", small) == "A drawing is at most 16 bytes.");
}

TEST_CASE("drawings build into marks after what is there, each item its drawing's, by owner") {
    const scene::Scene scene;
    Drawings drawings;
    CHECK(drawings.empty());
    const std::string report = drawings.set("c1", read(R"({"id": "d", "items": [
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0], [1, 1, 0]], "closed": true,
         "color": "#ff0000", "opacity": 0.5, "width": 2, "pattern": "dashed", "lift": 1.5,
         "hidden": "over"},
        {"kind": "point", "at": [0, 0, 5], "shape": "diamond", "tone": "caution"},
        {"kind": "line", "points": [[0, 0, 0]]},
        {"kind": "line", "points": [[10, 10], [50, 10]], "anchor": "view"},
        {"kind": "text", "at": [0, 0, 1], "text": "Pin", "layout": "service"},
        {"kind": "text", "at": [4, 8], "text": "Note", "anchor": "view", "align": "end"}]})"),
                                            scene);
    CHECK(report.starts_with(R"({"drawing": "d", "items": 6, "drawn": 5, "skipped": [)"));
    drawings.set("c2", read(R"({"id": "d", "items": [{"kind": "point", "at": [0, 0, 0]}]})"),
                 scene);

    // After what the kit drew: one item of it there already.
    Marks marks;
    marks.items.push_back({0, 0, std::nullopt, Show{}});
    marks.segments.push_back({});
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    REQUIRE(items.size() == 6);
    REQUIRE(marks.items.size() == 7);
    for (u32 m = 1; m < 7; ++m) {
        CHECK(marks.items[m].layer == kDrawnLayer);
    }
    CHECK(items[0].drawing == 0);
    CHECK(items[0].item == 0);
    CHECK(items[2].item == 3); // the skipped item has no marks, and no place among them
    CHECK(items[5].drawing == 1);
    CHECK(drawings.owner(1) == "c2");
    CHECK(drawings.id(1) == "d");

    // The closed line: three strokes, its own colour at half opacity, the dashes it names, lifted
    // and drawn over what hides it.
    REQUIRE(marks.patterns.size() == 1);
    CHECK(marks.patterns[0].period == 8.0f);
    usize s = 1;
    for (; s < 4; ++s) {
        const MarkSegment& stroke = marks.segments[s];
        CHECK(stroke.mark == 1);
        CHECK((stroke.flags & kMarkOwn) != 0);
        CHECK((stroke.flags & (kMarkToneColor | kMarkView)) == 0);
        CHECK(stroke.color == 0x800000FFu);
        CHECK(stroke.b.w == 2.0f);
        CHECK((stroke.look & kMarkPatternMask) == 1);
        CHECK(((stroke.look & kMarkHiddenMask) >> kMarkHiddenShift) == kHiddenOver);
        CHECK(((stroke.look & kMarkBiasMask) >> kMarkBiasShift) == 6); // quarter points
    }
    // The point: a diamond dot, the tone's colour, lifted by half its size so it shows whole.
    const MarkSegment& dot = marks.segments[s++];
    CHECK(strokeOf(dot) == kStrokeDot);
    CHECK(((dot.look >> kMarkDotShift) & 0x3u) == kDotDiamond);
    CHECK((dot.flags & kMarkToneColor) != 0);
    CHECK((dot.flags & kMarkToneMask) == u32(Tone::Caution));
    CHECK(dot.b.w == 6.0f);
    CHECK(((dot.look & kMarkBiasMask) >> kMarkBiasShift) == 12); // in quarter points
    // On the view: its points as given, flagged so.
    const MarkSegment& onView = marks.segments[s++];
    CHECK((onView.flags & kMarkView) != 0);
    CHECK(onView.a.x == 10.0f);
    CHECK(onView.b.x == 50.0f);
    CHECK(onView.mark == 3);
    // The other owner's point.
    CHECK(marks.segments[s++].mark == 6);
    CHECK(marks.segments.size() == s);

    // Text: the service's as a pin, the fixed as a label where it was put.
    REQUIRE(marks.pins.size() == 1);
    CHECK(marks.pins[0].mark == 4);
    REQUIRE(marks.labels.size() == 1);
    CHECK(marks.labels[0].mark == 5);
    CHECK(marks.labels[0].onView);
    CHECK(marks.labels[0].align == 2);

    // Cleared by their owner alone.
    CHECK_FALSE(drawings.clear("c3", ""));
    CHECK(drawings.clear("c1", "d"));
    CHECK_FALSE(drawings.clear("c1", "d"));
    CHECK(drawings.clear("c2", ""));
    CHECK(drawings.empty());
}

TEST_CASE("a mesh's field: a value a point, through a named map or stops, over its range") {
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [-1, 0, 3]}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [1, 2, 3], "map": ["#000000", "#ff0000"], "range": [0, 10]}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [1, 2]}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [1, 2, 3], "map": "jet"}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [1, 2, 3], "map": ["#000000"]}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [1, 2, 3], "range": [5, 5]}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"values": [1, "two", 3]}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "field": {"map": "grey"}},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "field": {"values": [1, 2]}}]})");
    REQUIRE(drawing.items.size() == 9);
    CHECK(drawing.skipped ==
          std::vector<std::string>{
              "Item 2: its field has 2 values, and it has 3 points: one a point.",
              "Item 3: its field's map, jet, is not viridis, inferno, coolwarm or grey.",
              "Item 4: its field's map is not 2 to 64 colours like \"#rrggbb\".",
              "Item 5: its field's range is not two numbers, the first below the second.",
              "Item 6: its field's values are not numbers within 10^30.",
              "Item 7: its field has no values.",
              "Item 8: a line has no field; a mesh has.",
          });
    // Viridis over the values' own range, without one given.
    REQUIRE(drawing.items[0].field.has_value());
    const DrawField& own = *drawing.items[0].field;
    CHECK(own.values == std::vector<float>{-1, 0, 3});
    CHECK(own.low == -1.0f);
    CHECK(own.high == 3.0f);
    CHECK(own.map == *render::namedColourMap("viridis"));
    // Stops, red in the low byte, blended evenly; the range as given.
    const DrawField& given = *drawing.items[1].field;
    CHECK(given.low == 0.0f);
    CHECK(given.high == 10.0f);
    CHECK(given.map[0] == 0xFF000000u);
    CHECK(given.map[255] == 0xFF0000FFu);
    CHECK(render::colourAt(given.map, 0.5f) == 0xFF000080u);
}

TEST_CASE("colour maps: named ones run as matplotlib's, and lookups blend between colours") {
    const render::ColourMap viridis = *render::namedColourMap("viridis");
    CHECK(viridis[0] == 0xFF540144u);   // #440154, red in the low byte
    CHECK(viridis[255] == 0xFF25E7FDu); // #FDE725
    CHECK(render::colourAt(viridis, -1.0f) == viridis[0]);
    CHECK(render::colourAt(viridis, 2.0f) == viridis[255]);
    const render::ColourMap grey = *render::namedColourMap("gray");
    CHECK(grey[128] == 0xFF808080u);
    CHECK_FALSE(render::namedColourMap("turbo").has_value());
}

TEST_CASE("a legend: a bar of its map on the view, its ticks' values and its title") {
    const Drawing drawing = read(R"({"id": "d", "items": [
        {"kind": "legend", "at": [10, 20], "map": "inferno", "range": [0, 350], "title": "Stress"},
        {"kind": "legend", "at": [10, 20], "range": [-1, 1], "ticks": [-1, 0, 0.5], "bar": [8, 90],
         "direction": "right"},
        {"kind": "legend", "at": [10, 20, 0], "range": [0, 1]},
        {"kind": "legend", "at": [10, 20]},
        {"kind": "legend", "at": [10, 20], "range": [0, 1], "ticks": [2]},
        {"kind": "legend", "at": [10, 20], "range": [0, 1], "ticks": 1},
        {"kind": "legend", "at": [10, 20], "range": [0, 1], "direction": "down"},
        {"kind": "legend", "at": [10, 20], "range": [0, 1], "bar": [0, 10]},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "map": "grey"}]})");
    REQUIRE(drawing.items.size() == 9);
    CHECK(drawing.skipped ==
          std::vector<std::string>{
              "Item 2: a legend has one point, its at, two numbers on the view.",
              "Item 3: a legend has a range: the values at its map's ends.",
              "Item 4: a tick is outside its range.",
              "Item 5: its ticks are not 2 to 11, or up to 11 values.",
              "Item 6: its direction is not up or right.",
              "Item 7: its bar is not a width and a length, each 1 to 1,000 points.",
              "Item 8: a line has no map; a legend has.",
          });
    const DrawItem& first = drawing.items[0];
    CHECK(first.kind == DrawItem::Kind::Legend);
    CHECK(first.look.onView);
    CHECK(first.text == "Stress");
    CHECK(first.tickCount == 5);
    REQUIRE(first.field.has_value());
    CHECK(first.field->map == *render::namedColourMap("inferno"));
    CHECK(first.field->high == 350.0f);
    CHECK(drawing.items[1].ticks == std::vector<double>{-1, 0, 0.5});
    CHECK(drawing.items[1].tickCount == 0);
    CHECK(drawing.items[1].across);

    // Built: 128 pieces of the bar, its outline, a tick and a value each, and the title.
    const scene::Scene scene;
    Drawings drawings;
    drawings.set("c1", drawing, scene);
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    usize pieces = 0, ink = 0;
    for (const MarkSegment& s : marks.segments) {
        CHECK((s.flags & kMarkView) != 0);
        ((s.flags & kMarkSmoothA) != 0 && (s.flags & kMarkSmoothB) != 0 && s.b.w > 1.0f ? pieces
                                                                                        : ink)++;
    }
    CHECK(pieces == 2 * 128);
    CHECK(ink == 4 + 5 + 4 + 3); // outlines and ticks
    std::vector<std::string> texts;
    for (const MarkLabel& label : marks.labels) {
        CHECK(label.onView);
        std::string text;
        for (const u32 code : label.text) {
            text += char(code);
        }
        texts.push_back(text);
    }
    CHECK(texts ==
          std::vector<std::string>{"0", "87.5", "175", "262.5", "350", "Stress", "-1", "0", "0.5"});
    // Low at the bottom of an upright bar: the first piece is the map's first colour, lowest.
    const MarkSegment& lowest = marks.segments[0];
    CHECK(lowest.color == render::colourAt(*render::namedColourMap("inferno"), 0.5f / 128.0f));
    CHECK(lowest.a.y > lowest.b.y);
    CHECK(lowest.a.y == doctest::Approx(20.0 + 1.8 * 11.0 + 160.0));
}

TEST_CASE(
    "a legend's title stands clear of its top value; text the labels can't draw is reported") {
    const scene::Scene scene;
    Drawings drawings;
    const std::string report = drawings.set("c1", read(R"j({"id": "d", "items": [
        {"kind": "legend", "at": [10, 20], "map": "viridis", "range": [0, 350],
         "title": "Wall (mm)", "ticks": 5, "bar": [10, 120]},
        {"kind": "text", "at": [200, 20], "text": "A \u6f22 \u5b57", "anchor": "view"},
        {"kind": "text", "at": [200, 60], "text": "Plain", "anchor": "view"}]})j"),
                                            scene);
    CHECK(report == R"({"drawing": "d", "items": 3, "drawn": 3, )"
                    R"("missingGlyphs": [{"item": 1, "count": 2}]})");
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    LabelView view;
    view.viewport = {800, 400};
    view.pixelsPerPoint = 2.0f;
    const LabelLayout laid = layoutLabels(marks, view);
    CHECK(laid.missing == 2);
    const LayoutProblems problems = checkLayout(marks, view, laid);
    CHECK(problems.labels == 8); // five values, the title and two texts
    CHECK(problems.clean());
}

TEST_CASE("a legend's values are short, and a drawing has 16 legends at most") {
    const scene::Scene scene;
    Drawings drawings;
    drawings.set("c1", read(R"({"id": "d", "items": [{"kind": "legend", "at": [0, 0],
        "range": [-1, 2e6], "ticks": [0, 1e6, 0.000025, -0.5, 123456, 1.23456]}]})"),
                 scene);
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    std::vector<std::string> texts;
    for (const MarkLabel& label : marks.labels) {
        texts.push_back(std::string(label.text.begin(), label.text.end()));
    }
    CHECK(texts == std::vector<std::string>{"0", "1e6", "2.5e-5", "-0.5", "123000", "1.235"});

    std::string many = R"({"id": "d", "items": [)";
    for (u32 k = 0; k < 17; ++k) {
        many += std::format(R"({}{{"kind": "legend", "at": [0, 0], "range": [0, 1]}})",
                            k == 0 ? "" : ", ");
    }
    CHECK(refusal(many + "]}") == "The drawing has more than 16 legends.");
}

TEST_CASE("a mesh given by its id alone keeps the points and triangles of the last version's") {
    const scene::Scene scene;
    Drawings drawings;
    const std::string first = drawings.set("c1", read(R"({"id": "sim", "items": [
        {"kind": "mesh", "id": "sheet", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0],
         "triangles": [0, 1, 2], "field": {"values": [0, 1, 2]}},
        {"kind": "point", "id": "probe", "at": [0, 0, 0]}]})"),
                                           scene);
    CHECK(first.starts_with(R"({"drawing": "sim", "items": 2, "drawn": 2)"));
    Marks before;
    std::vector<DrawnItem> items;
    drawings.build(scene, before, items);

    // The next step: the values alone. Its id says which; unknown, it is skipped, as is a field
    // of another length, and an id given twice.
    const std::string next = drawings.set("c1", read(R"({"id": "sim", "items": [
        {"kind": "mesh", "id": "sheet", "field": {"values": [2, 1, 0]}, "colour": "#ff0000"},
        {"kind": "mesh", "id": "wing", "field": {"values": [1, 2, 3]}},
        {"kind": "mesh", "id": "probe"},
        {"kind": "point", "id": "sheet", "at": [0, 0, 0]}]})"),
                                          scene);
    CAPTURE(next);
    CHECK(next ==
          R"({"drawing": "sim", "items": 4, "drawn": 1, "skipped": [)"
          R"("Item 1: it has no positions, and the drawing's last version has no mesh wing.", )"
          R"("Item 2: it has no positions, and the drawing's last version has no mesh probe.", )"
          R"("Item 3: its id, sheet, is another item's."]})");
    Marks after;
    items.clear();
    drawings.build(scene, after, items);
    REQUIRE(after.meshes.size() == 1);
    CHECK(after.meshRequest == before.meshRequest); // the same points: nothing to pack again
    REQUIRE(after.fields.size() == 1);
    CHECK(after.fields[0].values == std::vector<float>{2, 1, 0});
    CHECK(after.meshes[0].color == 0x0000FFu); // red in the low byte

    // Kept again: the arrays carry on from version to version. A field of the wrong length
    // skips it, and then there is none to keep.
    drawings.set("c1", read(R"({"id": "sim", "items": [{"kind": "mesh", "id": "sheet"}]})"), scene);
    Marks third;
    drawings.build(scene, third, items);
    CHECK(third.meshRequest == before.meshRequest);
    const std::string wrong =
        drawings.set("c1", read(R"({"id": "sim", "items": [{"kind": "mesh", "id": "sheet",
                    "field": {"values": [1, 2]}}]})"),
                     scene);
    CHECK(wrong.find("Item 0: its field has 2 values, and it has 3 points: one a point.") !=
          std::string::npos);
    const std::string gone = drawings.set(
        "c1", read(R"({"id": "sim", "items": [{"kind": "mesh", "id": "sheet"}]})"), scene);
    CHECK(gone.find("has no mesh sheet") != std::string::npos);
    // Another owner's drawing of the same id is not this one's last version.
    const std::string other = drawings.set(
        "c2", read(R"({"id": "sim", "items": [{"kind": "mesh", "id": "sheet"}]})"), scene);
    CHECK(other.find("has no mesh sheet") != std::string::npos);
}

TEST_CASE(
    "a mesh's cap, outline and edges: read, refused where not a mesh's, and its edges' look") {
    const Drawing drawing = read(R"({"id": "d", "look": {"width": 2}, "items": [
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "colour": "#2060d0", "opacity": 0.35, "cap": false, "outline": false,
         "edges": {"pattern": "phantom", "hidden": "faint"}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "edges": false},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "tone": "caution", "edges": {"colour": "#ff0000", "opacity": 0.5, "width": 3}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "cap": "no"},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "edges": "dashed"},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "edges": {"frame": {"part": "#5"}}},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2],
         "edges": {"width": 0}},
        {"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "edges": false},
        {"kind": "point", "at": [0, 0, 0], "cap": false},
        {"kind": "mesh", "id": "kept", "edges": {}, "outline": true}]})");
    CHECK(drawing.skipped == std::vector<std::string>{
                                 "Item 3: its cap is not true or false.",
                                 "Item 4: its edges are not a look, nor false.",
                                 "Item 5: its edges' frame is the mesh's.",
                                 "Item 6: its edges' width is not above 0 and at most 100 points.",
                                 "Item 7: a line has no edges; a mesh has.",
                                 "Item 8: a point has no cap; a mesh has.",
                             });
    // A phantom: no cap, no outline, its own edges in the pattern named, faint where hidden; in
    // the mesh's colour and the drawing's width, at an opacity of 1 where the mesh is faint.
    const DrawItem& phantom = drawing.items[0];
    CHECK_FALSE(phantom.cap);
    CHECK_FALSE(phantom.outline);
    CHECK(phantom.edges == DrawItem::Edges::Own);
    CHECK(phantom.edgeLook.dashes == std::vector<float>{14, 2, 2, 2, 2, 2});
    CHECK(phantom.edgeLook.hidden == kHiddenFaint);
    CHECK(phantom.edgeLook.color == phantom.look.color);
    CHECK(phantom.edgeLook.width == 2.0f);
    CHECK(phantom.edgeLook.opacity == 1.0f);
    CHECK(phantom.look.opacity == 0.35f);
    CHECK(drawing.items[1].edges == DrawItem::Edges::None);
    CHECK(drawing.items[1].cap);
    CHECK(drawing.items[1].outline);
    // Its edges' own colour over the mesh's tone, their opacity and width their own.
    const DrawLook& own = drawing.items[2].edgeLook;
    CHECK(own.color == 0xFF0000FFu);
    CHECK(own.opacity == 0.5f);
    CHECK(own.width == 3.0f);
    CHECK(drawing.items[9].kept);
    CHECK(drawing.items[9].edges == DrawItem::Edges::Own);
}

TEST_CASE("a mesh drawn with its own edges: its creases as strokes, its outline kept for a view") {
    const scene::Scene scene;
    Drawings drawings;
    // A box, each face its own four points.
    std::string positions, triangles;
    const int c[8][3] = {{0, 0, 0}, {2, 0, 0}, {2, 2, 0}, {0, 2, 0},
                         {0, 0, 2}, {2, 0, 2}, {2, 2, 2}, {0, 2, 2}};
    const int faces[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4},
                             {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
    for (int f = 0; f < 6; ++f) {
        for (const int k : faces[f]) {
            positions +=
                fmt("{}{}, {}, {}", positions.empty() ? "" : ", ", c[k][0], c[k][1], c[k][2]);
        }
        const int b = 4 * f;
        triangles += fmt("{}{}, {}, {}, {}, {}, {}", triangles.empty() ? "" : ", ", b, b + 1, b + 2,
                         b, b + 2, b + 3);
    }
    const auto box = [&](const std::string& more) {
        return fmt(R"({{"kind": "mesh", "id": "box", "positions": [{}], "triangles": [{}]{}}})",
                   positions, triangles, more);
    };
    drawings.set("c1",
                 read(fmt(R"({{"id": "d", "items": [{}, {}]}})",
                          box(R"(, "colour": "#2060d0", "opacity": 0.35, "cap": false,
                                 "edges": {"pattern": "dashed", "width": 1.5})"),
                          R"({"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0],
                              "triangles": [0, 1, 2], "edges": false, "outline": false})")),
                 scene);
    Marks marks;
    std::vector<DrawnItem> items;
    drawings.build(scene, marks, items);
    REQUIRE(marks.meshes.size() == 2);
    CHECK(marks.meshes[0].drawn == (kStateOpen | kStateNoEdges | kStateNoOutline));
    CHECK(marks.meshes[1].drawn == (kStateNoEdges | kStateNoOutline));
    // Its twelve edges, one stroke each, in its colour at full opacity, dashed, as the mesh's item.
    REQUIRE(marks.segments.size() == 12);
    REQUIRE(marks.patterns.size() == 1);
    for (const MarkSegment& s : marks.segments) {
        CHECK(s.mark == 0);
        CHECK((s.flags & kMarkOwn) != 0);
        CHECK((s.flags & kMarkToneColor) == 0);
        CHECK(s.color == 0xFFD06020u);
        CHECK(s.b.w == 1.5f);
        CHECK((s.look & kMarkPatternMask) == 1);
        const simd_float4 d = s.b - s.a;
        CHECK(std::abs(d.x) + std::abs(d.y) + std::abs(d.z) == 2.0f); // along one axis
    }
    // Its outline is the view's to find: none across a box's faces, from anywhere.
    REQUIRE(marks.outlines.size() == 1);
    CHECK(marks.outlines[0].mark == 0);
    CHECK(marks.outlines[0].placements.size() == 1);
    std::vector<MarkSegment> outlined;
    CHECK(marks.outlined({simd_make_double3(9, -5, 4), true}, outlined).empty());

    // Its edges stay found as the mesh is drawn again by its id; drawn without its own, they go.
    const MeshEdges* found = marks.outlines[0].edges.get();
    drawings.set("c1", read(R"({"id": "d", "items": [{"kind": "mesh", "id": "box",
                                  "edges": {"pattern": "dashed"}}]})"),
                 scene);
    Marks again;
    drawings.build(scene, again, items);
    REQUIRE(again.outlines.size() == 1);
    CHECK(again.outlines[0].edges.get() == found);
    CHECK(again.meshRequest.size() > 0);
    drawings.set("c1", read(R"({"id": "d", "items": [{"kind": "mesh", "id": "box"}]})"), scene);
    Marks plain;
    drawings.build(scene, plain, items);
    CHECK(plain.outlines.empty());
    CHECK(plain.segments.empty());
    CHECK(plain.meshes[0].drawn == 0);
}

TEST_CASE("a mesh's outline from an eye: strokes in its edges' look, after the patterns") {
    const scene::Scene scene;
    Drawings drawings;
    // The side of a tube, 32 facets round, radius 10.
    std::string positions, triangles;
    for (int k = 0; k < 32; ++k) {
        const double a = 2.0 * std::numbers::pi * k / 32;
        positions += fmt("{}{}, {}, 0, {}, {}, 10", positions.empty() ? "" : ", ", 10 * std::cos(a),
                         10 * std::sin(a), 10 * std::cos(a), 10 * std::sin(a));
        const int i = 2 * k, j = 2 * ((k + 1) % 32);
        triangles += fmt("{}{}, {}, {}, {}, {}, {}", triangles.empty() ? "" : ", ", i, j, j + 1, i,
                         j + 1, i + 1);
    }
    drawings.set("c1",
                 read(fmt(R"({{"id": "d", "items": [{{"kind": "mesh", "positions": [{}],
                     "triangles": [{}], "tone": "note", "edges": {{"pattern": "phantom"}},
                     "frame": {{"part": "#1"}}}}, {{"kind": "line", "points": [[0, 0, 0], [1, 0, 0]],
                     "pattern": "dashed"}}]}})",
                          positions, triangles)),
                 scene);
    // Its frame resolves to nothing in an empty scene: not drawn, no outline.
    Marks none;
    std::vector<DrawnItem> items;
    drawings.build(scene, none, items);
    CHECK(none.outlines.empty());

    drawings.set("c1",
                 read(fmt(R"({{"id": "d", "items": [{{"kind": "line", "points": [[0, 0, 0],
                     [1, 0, 0]], "pattern": "dashed"}}, {{"kind": "mesh", "positions": [{}],
                     "triangles": [{}], "tone": "caution", "edges": {{"pattern": "phantom"}}}}]}})",
                          positions, triangles)),
                 scene);
    Marks marks;
    drawings.build(scene, marks, items);
    REQUIRE(marks.patterns.size() == 2); // the line's, then the edges'
    REQUIRE(marks.outlines.size() == 1);
    const usize rims = marks.segments.size() - 1; // after the line's stroke
    CHECK(rims == 64);
    std::vector<MarkSegment> outlined;
    const std::span<const MarkSegment> seen =
        marks.outlined({simd_make_double3(1, 0, 0), false}, outlined);
    // The patterns, where strokes find them, then two lines along its sides.
    REQUIRE(seen.size() == 2 + 2);
    CHECK(strokeOf(seen[0]) == kStrokeNone);
    CHECK(strokeOf(seen[1]) == kStrokeNone);
    for (usize k = 2; k < 4; ++k) {
        CHECK(seen[k].mark == 1);
        CHECK((seen[k].flags & kMarkToneColor) != 0);
        CHECK((seen[k].flags & kMarkToneMask) == u32(Tone::Caution));
        CHECK((seen[k].look & kMarkPatternMask) == 2);
        CHECK(std::abs(std::abs(seen[k].a.y) - 10.0f) < 1e-4f);
        CHECK(std::abs(seen[k].a.z - seen[k].b.z) == 10.0f);
    }
}
