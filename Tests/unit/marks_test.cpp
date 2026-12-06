// The strokes the shown layers' shapes draw (ADR 0020, decision 6; annotate/marks.h): every kind
// of shape, the length along a line running on from stroke to stroke, shapes in a part's frame at
// every placement of it, and a frame that isn't one reported rather than guessed at.
#include "annotate/marks.h"
#include "base/json.h"
#include "kit/emphasis.h"
#include "kit/focus.h"
#include "kit/marks.h"
#include "scene/segment.h"

#include <doctest/doctest.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <string>
#include <vector>

#include "cache/blob_writer.h"
#include "format/mesh_request.h"
#include "import.h"

using namespace geo;
using namespace geo::annotate;
using namespace geo::kit;

namespace {

std::string layerText(std::string_view id, std::string_view items) {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "{}", "title": "T",
                          "items": [{}]}})",
                       id, items);
}

u32 stroke(const MarkSegment& s) {
    return (s.flags & kMarkStrokeMask) >> kMarkStrokeShift;
}

simd_float3 at(const simd_float4& p) {
    return p.xyz;
}

} // namespace

TEST_CASE("nothing shown draws no marks") {
    const scene::Scene scene;
    const LayerSet layers;
    const Marks marks = buildMarks(layers, scene);
    CHECK(marks.empty());
    CHECK(marks.items.empty());
}

namespace {

// A row of three bolts, one part (product #5) placed at x 0, 20 and 40, on a plate (product #6),
// written as an importer writes a STEP file's tree and opened as a viewer opens it: in memory, so
// these run in WebAssembly too.
struct Row {
    static constexpr int bolt = 5;
    scene::Scene scene;
    std::vector<OpenFile> files{{{"row.step", std::nullopt, std::nullopt}, true}};
    LayerSet layers;

    Row() {
        import::ModelData data;
        data.info.flags = format::kModelSourceIds;
        data.definitions.push_back({{0, 0, 0}, {4, 4, 12}, 6, 0});
        data.definitions.push_back({{0, 0, 0}, {50, 10, 2}, 6, 0});
        data.definitionSources = {30, 31};
        const auto node = [&](u32 parent, u32 end, u32 first, u32 last, std::string_view name,
                              format::NodeKind kind, u32 id) {
            format::NodeRecord row{};
            row.parent = parent;
            row.subtreeEnd = end;
            row.firstOccurrence = first;
            row.occurrenceEnd = last;
            row.nameOffset = u32(data.strings.size());
            row.nameLength = u32(name.size());
            row.kind = u32(kind);
            row.sourceId = id;
            data.strings += name;
            data.nodes.push_back(row);
        };
        node(format::kNoParent, 5, 0, 4, "row", format::NodeKind::Assembly, 1);
        for (u32 b = 0; b < 3; ++b) {
            node(0, b + 2, b, b + 1, "bolt", format::NodeKind::Part, 11 + b);
        }
        node(0, 5, 3, 4, "plate", format::NodeKind::Part, 14);
        const auto place = [&](u32 definition, u32 n, float x, float y, float z, u32 solid) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, x, y, z};
            occurrence.definition = definition;
            occurrence.node = n;
            occurrence.sourceId = solid;
            data.occurrences.push_back(occurrence);
        };
        for (u32 b = 0; b < 3; ++b) {
            place(0, 1 + b, 20.0f * float(b), 0, 0, 30);
        }
        place(1, 4, -3, -3, -2, 31);
        data.usages = {{13, 5}, {14, 6}};
        char path[] = "/tmp/geomarksXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        {
            import::BlobStream stream(fd, nullptr);
            REQUIRE(stream.writeModel(data));
            REQUIRE(stream.finish({}));
        }
        close(fd);
        const int in = open(path, O_RDONLY);
        REQUIRE(in >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        const bool opened = scene::openCacheFile(in, segments, error);
        close(in);
        unlink(path);
        REQUIRE_MESSAGE(opened, error);
        scene::Document& document = scene.document(scene.addDocument());
        for (std::shared_ptr<scene::Segment>& segment : segments) {
            REQUIRE_MESSAGE(document.add(std::move(segment), error), error);
        }
    }

    json::Value set(std::string_view text) {
        const std::optional<LayerSet::Reported> reported = layers.set(text, files, scene);
        REQUIRE(reported.has_value());
        json::Value report;
        std::string error;
        REQUIRE_MESSAGE(json::parse(reported->json, report, error), error);
        return report;
    }
};

} // namespace

TEST_CASE("each kind of shape draws its strokes, in its tone and role") {
    Row row;
    const json::Value report = row.set(layerText("s", R"(
        {"id": "a", "title": "A", "tone": "caution", "shapes": [
          {"kind": "point", "at": [1, 2, 3], "tone": "critical"},
          {"kind": "polyline", "points": [[0, 0, 0], [3, 0, 0], [3, 4, 0]], "closed": true,
           "role": "limit"},
          {"kind": "circle", "center": [0, 0, 5], "normal": [0, 0, 1], "radius": 2},
          {"kind": "axis", "from": [0, 0, -1], "to": [0, 0, 9]},
          {"kind": "box", "min": [0, 0, 0], "max": [1, 2, 3], "role": "result"},
          {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2]},
          {"kind": "dimension", "from": [0, 0, 0], "to": [10, 0, 0], "role": "measure"}]},
        {"id": "b", "title": "B", "emphasis": [
          {"target": {"names": ["row", "plate"]}, "tone": "note"}]})"));
    // A mesh is read; where meshes can't be packed, as here, the report says so.
    REQUIRE(report["problems"].size() == 1);
    CHECK(report["problems"][0]["item"].asString() == "a");
    CHECK(report["problems"][0]["shape"].asNumber() == 5);
    CHECK(report["problems"][0]["status"].asString() == "unsupported");
    const Marks marks = buildMarks(row.layers, row.scene);
    // A point's two strokes, three sides, a circle's strokes, an axis and its end-on cross, a
    // box's twelve edges, nothing of a mesh, and a dimension with an arrow at each end.
    REQUIRE(marks.segments.size() == 2 + 3 + kCircleStrokes + 3 + 12 + 0 + 5);
    REQUIRE(marks.items.size() == 1); // b has no shapes
    CHECK(marks.items[0].layer == 0);
    CHECK(marks.items[0].item == 0);
    CHECK(marks.find(0, 0) == 0u);
    CHECK_FALSE(marks.find(0, 1));

    const auto tone = [](const MarkSegment& s) { return s.flags & kMarkToneMask; };
    const auto role = [](const MarkSegment& s) {
        return (s.flags & kMarkRoleMask) >> kMarkRoleShift;
    };
    const std::vector<MarkSegment>& s = marks.segments;
    CHECK(tone(s[0]) == u32(Tone::Critical)); // its own
    CHECK(tone(s[2]) == u32(Tone::Caution));  // the item's
    CHECK(stroke(s[0]) == kStrokeCross);
    CHECK((s[1].flags & kMarkSecond) != 0);
    CHECK(role(s[2]) == kRoleLimit);
    CHECK(role(s[5]) == kRoleFeature);
    const usize axis = 2 + 3 + kCircleStrokes;
    CHECK(stroke(s[axis]) == kStrokeAxis);
    CHECK(stroke(s[axis + 1]) == kStrokeEndOn);
    CHECK(role(s[axis + 3]) == kRoleResult);
    const usize dimension = axis + 3 + 12;
    CHECK(stroke(s[dimension]) == kStrokeLine);
    CHECK(role(s[dimension]) == kRoleMeasure);
    for (usize k = dimension + 1; k < s.size(); ++k) {
        CHECK(stroke(s[k]) == kStrokeArrow);
    }
    // Arrows at both ends, each pointing away from the other end.
    CHECK(simd_distance(at(s[dimension + 1].a), simd_make_float3(0, 0, 0)) < 1e-6f);
    CHECK(simd_distance(at(s[dimension + 3].a), simd_make_float3(10, 0, 0)) < 1e-6f);
    for (const MarkSegment& segment : s) {
        CHECK(segment.mark == 0);
    }

    // The box of its marks, for framing a focus on it.
    const Aabb box = marks.items[0].bounds.value();
    CHECK(box.min.z == doctest::Approx(-1.0));
    CHECK(box.max.x == doctest::Approx(10.0));
}

TEST_CASE("the length along a line runs on from stroke to stroke, round a circle too") {
    Row row;
    row.set(layerText("s", R"(
        {"id": "a", "title": "A", "shapes": [
          {"kind": "polyline", "points": [[0, 0, 0], [3, 0, 0], [3, 4, 0], [6, 8, 0]]},
          {"kind": "circle", "center": [0, 0, 0], "normal": [1, 1, 0], "radius": 5}]})"));
    const Marks marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.segments.size() == 3 + kCircleStrokes);
    const std::vector<MarkSegment>& s = marks.segments;
    CHECK(s[0].a.w == 0.0f);
    CHECK(s[1].a.w == doctest::Approx(3.0));
    CHECK(s[2].a.w == doctest::Approx(7.0));
    for (usize k = 0; k + 1 < 3; ++k) {
        // Each starts where the last ended, so a pattern runs on across the joint.
        CHECK(simd_distance(at(s[k].b), at(s[k + 1].a)) == 0.0f);
        CHECK(s[k].a.w + simd_distance(at(s[k].a), at(s[k].b)) == doctest::Approx(s[k + 1].a.w));
    }
    // Round the circle, every point at its radius in its plane, and closed.
    double around = 0.0;
    for (usize k = 3; k < s.size(); ++k) {
        CHECK(simd_length(at(s[k].a)) == doctest::Approx(5.0).epsilon(1e-5));
        CHECK(std::abs(at(s[k].a).x + at(s[k].a).y) < 1e-4f);
        around += simd_distance(at(s[k].a), at(s[k].b));
    }
    CHECK(simd_distance(at(s.back().b), at(s[3].a)) < 1e-5f);
    CHECK(around == doctest::Approx(2.0 * std::numbers::pi * 5.0).epsilon(1e-3));
    CHECK(s.back().a.w + simd_distance(at(s.back().a), at(s.back().b)) ==
          doctest::Approx(around).epsilon(1e-5));

    // A joint that turns little is smooth, from both sides; a corner, and an open end, are not.
    const auto smooth = [&](usize k) {
        return std::pair{(s[k].flags & kMarkSmoothA) != 0, (s[k].flags & kMarkSmoothB) != 0};
    };
    CHECK(smooth(0) == std::pair{false, false}); // an end, then a right angle
    CHECK(smooth(1) == std::pair{false, false}); // a right angle, then 37 degrees
    CHECK(smooth(2) == std::pair{false, false}); // 37 degrees, then an end
    for (usize k = 3; k < s.size(); ++k) {
        CHECK(smooth(k) == std::pair{true, true}); // round the circle, its last joint too
    }
}

TEST_CASE("a closed polyline's corner where it closes is no smoother than its others") {
    Row row;
    row.set(layerText("s", R"(
        {"id": "a", "title": "A", "shapes": [
          {"kind": "polyline", "points": [[0, 0, 0], [10, 0, 0], [20, 1, 0], [10, 10, 0]],
           "closed": true}]})"));
    const Marks marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.segments.size() == 4);
    const std::vector<MarkSegment>& s = marks.segments;
    CHECK((s[0].flags & kMarkSmoothA) == 0); // closing at a corner
    CHECK((s[0].flags & kMarkSmoothB) != 0); // 5.7 degrees
    CHECK((s[1].flags & kMarkSmoothA) != 0);
    CHECK((s[1].flags & kMarkSmoothB) == 0);
    CHECK((s[3].flags & kMarkSmoothB) == 0);
}

TEST_CASE("a shape in a part's frame is drawn at every placement of the part") {
    Row row;
    const json::Value report = row.set(layerText("s", std::format(R"(
        {{"id": "a", "title": "A", "shapes": [
          {{"kind": "point", "at": [2, 2, 6], "in": {{"part": "#{}"}}}},
          {{"kind": "box", "min": [0, 0, 0], "max": [4, 4, 12], "in": {{"part": "#{}"}}}}]}})",
                                                                  row.bolt, row.bolt)));
    CHECK(report["targets"]["ok"].asNumber() == 2);
    const Marks marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.segments.size() == 3 * 2 + 3 * 12);
    // The point at the middle of each bolt.
    std::vector<float> xs;
    for (const MarkSegment& s : marks.segments) {
        if (stroke(s) == kStrokeCross && (s.flags & kMarkSecond) == 0) {
            xs.push_back(s.a.x);
            CHECK(s.a.y == doctest::Approx(2.0));
            CHECK(s.a.z == doctest::Approx(6.0));
        }
    }
    std::sort(xs.begin(), xs.end());
    REQUIRE(xs.size() == 3);
    CHECK(xs[0] == doctest::Approx(2.0));
    CHECK(xs[1] == doctest::Approx(22.0));
    CHECK(xs[2] == doctest::Approx(42.0));
    // The box of all of them, for framing.
    CHECK(marks.items[0].bounds->min.x == doctest::Approx(0.0));
    CHECK(marks.items[0].bounds->max.x == doctest::Approx(44.0));
}

TEST_CASE("an item drawn at every placement of a part has a pin at each, all with its label") {
    Row row;
    row.set(layerText("s", std::format(R"(
        {{"id": "a", "title": "A", "label": "every bolt", "shapes": [
          {{"kind": "point", "at": [2, 2, 6], "in": {{"part": "#{}"}}}},
          {{"kind": "box", "min": [0, 0, 0], "max": [4, 4, 12], "in": {{"part": "#{}"}}}}]}},
        {{"id": "b", "title": "B", "label": "mixed", "shapes": [
          {{"kind": "point", "at": [2, 2, 6], "in": {{"part": "#{}"}}}},
          {{"kind": "point", "at": [100, 0, 0]}}]}},
        {{"id": "c", "title": "C", "label": "anchored", "anchor": [1, 2, 3], "shapes": [
          {{"kind": "point", "at": [2, 2, 6], "in": {{"part": "#{}"}}}}]}})",
                                       row.bolt, row.bolt, row.bolt, row.bolt)));
    const Marks marks = buildMarks(row.layers, row.scene);
    std::vector<MarkPin> a, b, c;
    for (const MarkPin& pin : marks.pins) {
        (pin.mark == 0 ? a : pin.mark == 1 ? b : c).push_back(pin);
    }
    // At the middle of the shapes at each placement, in the placements' order.
    REQUIRE(a.size() == 3);
    for (u32 k = 0; k < 3; ++k) {
        CHECK(a[k].anchor.x == doctest::Approx(2.0 + 20.0 * k));
        CHECK(a[k].anchor.y == doctest::Approx(2.0));
        CHECK(a[k].anchor.z == doctest::Approx(6.0));
        CHECK(a[k].label == shownLabel("every bolt"));
    }
    // Shapes placed differently share no placements: one pin amid them all, as an anchor gives.
    REQUIRE(b.size() == 1);
    CHECK(b[0].anchor.x == doctest::Approx((2.0 + 100.0) / 2));
    REQUIRE(c.size() == 1);
    CHECK(c[0].anchor.x == doctest::Approx(1.0));
}

TEST_CASE("an item naming one part placed several times has a pin at each placement") {
    Row row;
    row.set(layerText("s", std::format(R"(
        {{"id": "a", "title": "A", "label": "bolts",
          "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "caution"}}]}},
        {{"id": "b", "title": "B", "label": "bolt and plate",
          "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "caution"}},
                       {{"target": {{"occurrence": ["#1", "#14"]}}, "tone": "partner"}}]}},
        {{"id": "c", "title": "C", "label": "one bolt",
          "emphasis": [{{"target": {{"occurrence": ["#1", "#12"]}}, "tone": "note"}}],
          "places": [{{"frame": {{"min": [0, 0, 0], "max": [1, 1, 1]}},
                       "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "note"}}]}}]}})",
                                       row.bolt, row.bolt, row.bolt)));
    const Marks marks = buildMarks(row.layers, row.scene);
    std::vector<MarkPin> a, b, c;
    for (const MarkPin& pin : marks.pins) {
        (pin.mark == 0 ? a : pin.mark == 1 ? b : c).push_back(pin);
    }
    REQUIRE(a.size() == 3);
    for (u32 k = 0; k < 3; ++k) {
        CHECK(a[k].anchor.x == doctest::Approx(2.0 + 20.0 * k)); // each bolt's middle
        CHECK(a[k].anchor.z == doctest::Approx(6.0));
    }
    REQUIRE(b.size() == 1); // more than the one part: one pin amid them
    // A place's targets are named only there: its pin is the item's own bolt's.
    REQUIRE(c.size() == 1);
    CHECK(c[0].anchor.x == doctest::Approx(22.0));
}

TEST_CASE("an item's disclosure marks its strokes, and one shown as a pin always has one") {
    Row row;
    row.set(layerText("d", R"(
        {"id": "plain", "title": "Plain", "shapes": [{"kind": "point", "at": [0, 0, 0]}]},
        {"id": "quiet", "title": "Quiet", "show": {"overview": "pin", "aside": "nothing"},
         "shapes": [{"kind": "point", "at": [5, 0, 0]}]},
        {"id": "named", "title": "Named", "show": {"overview": "label"},
         "emphasis": [{"target": {"names": ["row", "plate"]}, "tone": "note"}]})"));
    const Marks marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.items.size() == 3);
    CHECK(marks.items[0].show == Show{});
    CHECK(marks.items[1].show == Show{Overview::Pin, Aside::Nothing});
    const auto hides = [&](u32 mark, u32 flag) {
        return std::all_of(marks.segments.begin(), marks.segments.end(), [&](const MarkSegment& s) {
            return s.mark != mark || (s.flags & flag) != 0;
        });
    };
    const auto any = [&](u32 mark) {
        return std::any_of(marks.segments.begin(), marks.segments.end(),
                           [&](const MarkSegment& s) { return s.mark == mark; });
    };
    REQUIRE(any(0));
    REQUIRE(any(1));
    CHECK(std::none_of(marks.segments.begin(), marks.segments.end(), [](const MarkSegment& s) {
        return s.mark == 0 && (s.flags & (kMarkHideIdle | kMarkHideAside)) != 0;
    }));
    CHECK(hides(1, kMarkHideIdle));
    CHECK(hides(1, kMarkHideAside));
    // No label nor anchor, yet a pin: amid its shapes, or amid what it names.
    const auto pins = [&](u32 mark) {
        return std::count_if(marks.pins.begin(), marks.pins.end(),
                             [&](const MarkPin& p) { return p.mark == mark; });
    };
    CHECK(pins(0) == 0);
    CHECK(pins(1) == 1);
    CHECK(pins(2) == 1);
    // How much each shows, by whether nothing, it, or another is focused.
    CHECK(shownNow(marks.items[1], 1, 0) == Shown::Pin);
    CHECK(shownNow(marks.items[1], 1, 2) == Shown::All);
    CHECK(shownNow(marks.items[1], 1, 1) == Shown::Nothing);
    CHECK(shownNow(marks.items[1], 1, kMarkFocusElsewhere) == Shown::Nothing);
    CHECK(shownNow(marks.items[2], 2, 0) == Shown::Label);
    CHECK(shownNow(marks.items[2], 2, 1) == Shown::Label); // faded, never more than before
}

TEST_CASE("an assembly whose parts lie apart is no frame: the report says so, and nothing draws") {
    Row row;
    const json::Value report = row.set(layerText("s", R"(
        {"id": "a", "title": "A", "shapes": [
          {"kind": "point", "at": [0, 0, 0], "in": {"names": ["row"]}},
          {"kind": "point", "at": [0, 0, 0], "in": {"names": ["row", "nothing"]}},
          {"kind": "point", "at": [0, 0, 0], "in": {"names": ["row", "plate"]}}]})"));
    CHECK(report["targets"]["ok"].asNumber() == 1);
    CHECK(report["targets"]["unsupported"].asNumber() == 1);
    CHECK(report["targets"]["missing"].asNumber() == 1);
    REQUIRE(report["problems"].size() == 2);
    CHECK(report["problems"][0]["shape"].asNumber() == 0);
    CHECK(report["problems"][0]["status"].asString() == "unsupported");
    CHECK(report["problems"][1]["shape"].asNumber() == 1);
    CHECK(report["problems"][1]["status"].asString() == "missing");
    const Marks marks = buildMarks(row.layers, row.scene);
    CHECK(marks.segments.size() == 2); // the plate's point only
    // The Annotations list marks the item as having a problem.
    json::Value list;
    std::string error;
    REQUIRE(json::parse(row.layers.listJson(), list, error));
    CHECK(list["layers"][0]["items"][0]["problem"].asBool());
}

TEST_CASE("a hidden layer draws no marks, and the items' places follow the layers shown") {
    Row row;
    row.set(layerText("one", R"({"id": "a", "title": "A", "shapes": [
        {"kind": "point", "at": [0, 0, 0]}]})"));
    row.set(layerText("two", R"(
        {"id": "x", "title": "X"},
        {"id": "b", "title": "B", "shapes": [{"kind": "point", "at": [1, 0, 0]}]})"));
    Marks marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.items.size() == 2);
    CHECK(marks.find(1, 1) == 1u);
    CHECK(marks.segments.back().mark == 1);
    row.layers.setShown("one", false);
    marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.items.size() == 1);
    CHECK(marks.find(1, 1) == 0u);
    CHECK(marks.segments.size() == 2);
    CHECK(marks.segments[0].mark == 0);
}

TEST_CASE("focusing an item of shapes alone frames them, and shows the rest in its context") {
    Row row;
    row.set(layerText("s", R"(
        {"id": "a", "title": "A", "shapes": [
          {"kind": "polyline", "points": [[100, 0, 0], [110, 0, 0]]}]},
        {"id": "b", "title": "B"})"));
    // Not focused, nothing is toned; focused, nothing is, but all the rest is there to quiet.
    CHECK(compose(row.layers, row.scene).empty());
    const Focus onShapes{0, 0};
    const Composed composed = compose(row.layers, row.scene, &onShapes);
    REQUIRE(composed.tones.size() == row.scene.occurrenceCount());
    CHECK(std::all_of(composed.tones.begin(), composed.tones.end(), [](u8 t) { return t == 0; }));
    // An item with neither shapes nor targets changes nothing.
    const Focus onNothing{0, 1};
    CHECK(compose(row.layers, row.scene, &onNothing).empty());

    const Marks marks = buildMarks(row.layers, row.scene);
    const Item& item = row.layers.layers()[0].layer.items[0];
    const std::optional<Aabb> box =
        focusBox(item, row.scene, composed, marks.items[*marks.find(0, 0)].bounds);
    REQUIRE(box.has_value());
    CHECK(box->min.x == doctest::Approx(100.0));
    CHECK(box->max.x == doctest::Approx(110.0));
}

TEST_CASE("a polyline of the most points makes a stroke between each two") {
    Row row;
    std::string points;
    for (int k = 0; k < 100'000; ++k) {
        points += std::format("{}[{}, {}, 0]", k == 0 ? "" : ", ", k % 1000, k / 1000);
    }
    row.set(layerText("s", std::format(R"({{"id": "a", "title": "A", "shapes": [
        {{"kind": "polyline", "points": [{}]}}]}})",
                                       points)));
    const Marks marks = buildMarks(row.layers, row.scene);
    CHECK(marks.segments.size() == 99'999);
}

TEST_CASE("a point a thousand kilometres away is refused, and one far off is cut, not framed") {
    Row row;
    const json::Value report = row.set(layerText("s", R"(
        {"id": "a", "title": "A", "shapes": [
          {"kind": "point", "at": [2e9, 0, 0]},
          {"kind": "circle", "center": [0, 0, 0], "normal": [0, 0, 1], "radius": 1e300},
          {"kind": "mesh", "positions": [0, 0, 0, 1e10, 0, 0, 0, 1, 0], "triangles": [0, 1, 2]},
          {"kind": "point", "at": [5e8, 0, 0]}]})"));
    REQUIRE(report["skipped"].size() == 3);
    CHECK(report["skipped"][0].asString().find("shapes[0]: its at is not a point") !=
          std::string::npos);
    CHECK(report["skipped"][1].asString().find("radius") != std::string::npos);
    const Marks marks = buildMarks(row.layers, row.scene);
    REQUIRE(marks.segments.size() == 2);
    // The view's depth reaches a hundred times the model's radius from its middle, no further.
    const std::optional<Aabb> model = row.scene.bounds();
    REQUIRE(model.has_value());
    const Aabb reach = marks.reach(*model);
    CHECK(reach.max.x == doctest::Approx(model->center().x + 100.0 * model->radius()));
    CHECK(reach.min.x == doctest::Approx(model->min.x));
    CHECK(reach.max.y == doctest::Approx(model->max.y));
    // With no marks, the model's own.
    const Marks none;
    CHECK(none.reach(*model).max.x == model->max.x);
}

namespace {

// Packs a request as an importer does, and opens what it made as the viewer opens a pack.
scene::Document packed(std::span<const u8> request) {
    char path[] = "/tmp/geomeshesXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::ImportResult result;
    std::string error;
    const bool ok = import::importMesh(request, fd, nullptr, result, error);
    close(fd);
    REQUIRE_MESSAGE(ok, error);
    const int in = open(path, O_RDONLY);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    const bool opened = scene::openCacheFile(in, segments, error);
    close(in);
    unlink(path);
    REQUIRE_MESSAGE(opened, error);
    scene::Document document;
    for (std::shared_ptr<scene::Segment>& segment : segments) {
        REQUIRE_MESSAGE(document.add(std::move(segment), error), error);
    }
    return document;
}

// A tetrahedron, closed, with its corner at `x`.
std::string tetrahedron(double x) {
    return std::format(R"("positions": [{0}, 0, 0, {1}, 0, 0, {0}, 1, 0, {0}, 0, 1],
                          "triangles": [0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3])",
                       x, x + 1.0);
}

} // namespace

TEST_CASE("meshes become a request, packed as parts placed where their frames say") {
    Row row;
    row.layers.setMeshesDrawn(true);
    const json::Value report =
        row.set(layerText("s", std::format(R"(
        {{"id": "a", "title": "A", "tone": "critical", "shapes": [
          {{"kind": "mesh", {}}}, {{"kind": "point", "at": [0, 0, 0]}}]}},
        {{"id": "b", "title": "B", "shapes": [
          {{"kind": "mesh", {}, "tone": "partner", "in": {{"part": "#{}"}}}}]}})",
                                           tetrahedron(-10.0), tetrahedron(0.0), row.bolt)));
    CHECK(report["targets"]["ok"].asNumber() == 1);
    CHECK(report["problems"].size() == 0);
    const Marks marks = buildMarks(row.layers, row.scene);
    CHECK(marks.segments.size() == 2); // the point's
    REQUIRE(marks.meshes.size() == 2);
    CHECK(marks.meshes[0].mark == 0);
    CHECK(marks.meshes[0].tone == Tone::Critical);
    CHECK(marks.meshes[0].placements == 1);
    CHECK(marks.meshes[1].mark == 1);
    CHECK(marks.meshes[1].tone == Tone::Partner);
    CHECK(marks.meshes[1].placements == 3);
    // An item of a mesh alone is framed by it at every placement.
    REQUIRE(marks.items.size() == 2);
    CHECK(marks.items[1].bounds->min.x == doctest::Approx(0.0));
    CHECK(marks.items[1].bounds->max.x == doctest::Approx(41.0));
    CHECK(marks.items[1].bounds->max.z == doctest::Approx(1.0));
    // Packed: a part a mesh, placed in turn, each placement at its bolt.
    const scene::Document document = packed(marks.meshRequest);
    REQUIRE(document.hasModel());
    CHECK(document.isComplete());
    const format::SegmentView& model = document.model();
    REQUIRE(model.definitionInfos.size() == 2);
    REQUIRE(model.occurrences.size() == 4);
    CHECK(model.occurrences[0].definition == 0);
    CHECK(model.occurrences[0].transform[9] == 0.0f);
    for (u32 b = 0; b < 3; ++b) {
        CHECK(model.occurrences[1 + b].definition == 1);
        CHECK(model.occurrences[1 + b].transform[9] == doctest::Approx(20.0 * b));
    }
    CHECK(document.geometry(0)->boundsMin[0] == doctest::Approx(-10.0));
    CHECK(document.geometry(1)->boundsMax[0] == doctest::Approx(1.0));
    CHECK((document.geometry(0)->flags & kDefinitionOpen) == 0); // closed, so capped where cut
    // The same layers, the same request: nothing to pack again.
    CHECK(buildMarks(row.layers, row.scene).meshRequest == marks.meshRequest);
}

TEST_CASE("where meshes can't be packed, each is reported unsupported and none is asked for") {
    Row row;
    const json::Value report = row.set(layerText("s", std::format(R"(
        {{"id": "a", "title": "A", "shapes": [{{"kind": "mesh", {}}}]}})",
                                                                  tetrahedron(0.0))));
    CHECK(report["targets"]["unsupported"].asNumber() == 1);
    const Marks marks = buildMarks(row.layers, row.scene);
    CHECK(marks.meshes.empty());
    CHECK(marks.meshRequest.empty());
    CHECK(marks.items.empty());
}

TEST_CASE("a mesh whose frame doesn't resolve is neither asked for nor framed") {
    Row row;
    row.layers.setMeshesDrawn(true);
    const json::Value report =
        row.set(layerText("s", std::format(R"(
        {{"id": "a", "title": "A", "shapes": [
          {{"kind": "mesh", {}, "in": {{"part": "#99"}}}},
          {{"kind": "mesh", {}, "in": {{"names": ["row"]}}}}]}})",
                                           tetrahedron(0.0), tetrahedron(0.0))));
    CHECK(report["targets"]["missing"].asNumber() == 1);
    CHECK(report["targets"]["unsupported"].asNumber() == 1);
    const Marks marks = buildMarks(row.layers, row.scene);
    CHECK(marks.meshes.empty());
    CHECK(marks.meshRequest.empty());
}

TEST_CASE("a request the importer can't trust is refused") {
    Row row;
    row.layers.setMeshesDrawn(true);
    row.set(layerText("s", std::format(R"({{"id": "a", "title": "A", "shapes": [
        {{"kind": "mesh", {}}}]}})",
                                       tetrahedron(0.0))));
    const std::vector<u8> good = buildMarks(row.layers, row.scene).meshRequest;
    REQUIRE(!good.empty());
    const auto refused = [](std::vector<u8> bytes) {
        char path[] = "/tmp/geomeshesXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        import::ImportResult result;
        std::string error;
        const bool ok = import::importMesh(bytes, fd, nullptr, result, error);
        close(fd);
        unlink(path);
        return !ok && !error.empty();
    };
    std::vector<u8> bytes = good;
    bytes.pop_back();
    CHECK(refused(bytes)); // short
    bytes = good;
    bytes[8] = 2;
    CHECK(refused(bytes)); // another version
    // The header, the mesh, then a placement of twelve floats, three points, three indices.
    const usize mesh = sizeof(format::MeshRequestHeader);
    const usize placement = mesh + sizeof(format::MeshRequestMesh);
    const usize points = placement + sizeof(format::MeshPlacement);
    const usize indices = points + 4 * 3 * sizeof(float);
    bytes = good;
    const u32 far = 4;
    std::memcpy(&bytes[indices], &far, sizeof(far));
    CHECK(refused(bytes)); // an index past the mesh's points
    bytes = good;
    const float nan = std::nanf("");
    std::memcpy(&bytes[points], &nan, sizeof(nan));
    CHECK(refused(bytes)); // a point not a number
    bytes = good;
    std::memcpy(&bytes[placement + 9 * sizeof(float)], &nan, sizeof(nan));
    CHECK(refused(bytes)); // a placement not a number
    bytes = good;
    const u32 none = 0;
    std::memcpy(&bytes[mesh + 5 * sizeof(u32)], &none, sizeof(none));
    CHECK(refused(bytes)); // a mesh placed nowhere
    bytes = good;
    const u32 many = format::kMaxRequestMeshes + 1;
    std::memcpy(&bytes[12], &many, sizeof(many));
    CHECK(refused(bytes)); // more meshes than any request has
}
