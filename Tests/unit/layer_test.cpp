// Annotation layers are read as untrusted documents: within limits, refused whole when over one,
// and with anything malformed in an item skipped and listed rather than guessed at.
#include "base/time.h"
#include "cache/blob_writer.h"
#include "format/blob.h"
#include "kit/layer.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace geo;
using namespace geo::annotate;
using namespace geo::kit;

namespace {

// A layer document with `items` spliced into its list.
std::string layerWith(std::string_view items, std::string_view extra = "") {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "test", "title": "Test",
                         {} "items": [{}]}})",
                       extra, items);
}

Layer read(const std::string& text) {
    Layer layer;
    std::string error;
    REQUIRE_MESSAGE(readLayer(text, layer, error), error);
    return layer;
}

std::string refusal(const std::string& text, const LayerLimits& limits = {}) {
    Layer layer;
    std::string error;
    CHECK_FALSE(readLayer(text, layer, error, limits));
    CHECK_FALSE(error.empty());
    return error;
}

bool mentions(const std::vector<std::string>& lines, std::string_view text) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) {
        return line.find(text) != std::string::npos;
    });
}

// A rig: root "rig" (#1) holding two "arm" assemblies (usages #10, #11), each with a "pin" (#20,
// #21 placing product #5), as an importer writes them.
struct Rig {
    std::vector<u8> bytes;
    format::SegmentView view;

    Rig() {
        import::ModelData data;
        data.info.flags = format::kModelSourceIds | format::kModelFaceIds;
        data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 6, 0});
        data.definitionSources = {30};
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
        node(format::kNoParent, 5, 0, 2, "rig", format::NodeKind::Assembly, 1);
        node(0, 3, 0, 1, "arm", format::NodeKind::Assembly, 10);
        node(1, 3, 0, 1, "pin", format::NodeKind::Part, 20);
        node(0, 5, 1, 2, "arm", format::NodeKind::Assembly, 11);
        node(3, 5, 1, 2, "pin", format::NodeKind::Part, 21);
        for (const u32 n : {2u, 4u}) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
            occurrence.node = n;
            occurrence.sourceId = 30;
            data.occurrences.push_back(occurrence);
        }
        data.usages = {{11, 2}, {21, 5}};
        char path[] = "/tmp/geolayerXXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        import::BlobStream stream(fd, nullptr);
        REQUIRE(stream.writeModel(data));
        REQUIRE(stream.finish({}));
        bytes.resize(usize(lseek(fd, 0, SEEK_END)));
        REQUIRE(pread(fd, bytes.data(), bytes.size(), 0) == ssize_t(bytes.size()));
        close(fd);
        unlink(path);
        std::span<const format::SegmentEntry> segments;
        std::string error;
        REQUIRE(format::parseHeader(bytes, segments, error));
        const std::span<const u8> segment =
            std::span<const u8>(bytes).subspan(usize(segments[0].offset), usize(segments[0].size));
        REQUIRE_MESSAGE(format::parseSegment(segment, view, error), error);
    }
};

} // namespace

TEST_CASE("a layer names the root with no names, and a node that has none with an empty one") {
    const Layer layer = read(layerWith(R"(
        {"id": "whole", "title": "Whole", "emphasis": [{"target": {"names": []}, "tone": "note"}]},
        {"id": "unnamed", "title": "Unnamed", "emphasis": [{"target": {"names": ["", ["", 1]]}, "tone": "note"}]})"));
    REQUIRE(layer.items.size() == 2);
    CHECK(layer.skipped.empty());
    CHECK(layer.items[0].emphasis[0].target.form == Target::Form::Names);
    CHECK(layer.items[0].emphasis[0].target.names.empty());
    const std::vector<NameStep>& steps = layer.items[1].emphasis[0].target.names;
    REQUIRE(steps.size() == 2);
    CHECK(steps[0].name.empty());
    CHECK(steps[1].instance == 1);
}

TEST_CASE("a layer reads its items, their emphasis and views") {
    const Layer layer = read(layerWith(R"(
        {"id": "a", "title": "Gap", "label": "0.4 mm", "body": "Line one\nline two",
         "emphasis": [{"target": {"occurrence": ["#1", "#10", "#20"]}, "tone": "caution"},
                      {"target": {"names": ["rig", ["arm", 1]], "faces": ["#7"]}, "tone": "critical"},
                      {"target": {"part": "#5"}, "tone": "reference"}],
         "view": {"frame": {"min": [0, 0, 0], "max": [1, 2, 3]}, "from": [1, -1, 1],
                  "section": [{"point": [0, 0, 0.5], "normal": [0, 0, 1]}]},
         "reveal": false, "shapes": [{"kind": "point", "at": [0, 0, 0]}], "future": {"x": 1}},
        {"id": "b", "title": "Plain"})",
                                       R"("model": {"name": "rig.step", "bytes": 1234,
                                         "hash": "000102030405060708090a0b0c0d0eff"},)"));
    REQUIRE(layer.items.size() == 2);
    CHECK(layer.skipped.empty());
    const Item& a = layer.items[0];
    CHECK(a.body == "Line one\nline two");
    REQUIRE(a.emphasis.size() == 3);
    CHECK(a.emphasis[0].target.path == std::vector<u32>{1, 10, 20});
    CHECK(a.emphasis[1].target.form == Target::Form::Names);
    CHECK(a.emphasis[1].target.names[1].name == "arm");
    CHECK(a.emphasis[1].target.names[1].instance == 1);
    CHECK(a.emphasis[1].target.names[0].instance == NameStep::kOnly);
    CHECK(a.emphasis[1].target.faces == std::vector<u32>{7});
    CHECK(a.emphasis[2].target.part == 5);
    CHECK(a.markTone() == Tone::Critical); // its strongest
    CHECK(layer.items[1].markTone() == Tone::Note);
    CHECK_FALSE(a.reveal);
    REQUIRE(a.shapes.size() == 1);
    CHECK(a.shapes[0].kind == Shape::Kind::Point);
    REQUIRE(a.view.frame);
    CHECK(a.view.frame->max[2] == 3);
    REQUIRE(a.view.section.size() == 1);
    REQUIRE(layer.model);
    CHECK(layer.model->bytes == 1234u);
    CHECK((*layer.model->hash)[15] == 0xFF);
}

#ifdef GEO_TEST_SOURCE_DIR
TEST_CASE("every published example layer reads whole") {
    const std::filesystem::path folder =
        std::filesystem::path(GEO_TEST_SOURCE_DIR) / "Docs/api/examples";
    u32 layers = 0;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        if (!entry.path().string().ends_with(".annotations.json")) {
            continue;
        }
        std::ifstream in(entry.path());
        std::stringstream text;
        text << in.rdbuf();
        const Layer layer = read(text.str());
        CHECK_MESSAGE(layer.skipped.empty(), entry.path().filename().string());
        CHECK(!layer.items.empty());
        ++layers;
    }
    CHECK(layers == 6);
}
#endif

TEST_CASE("a document that is not a layer, or breaks a limit, is refused whole") {
    CHECK(refusal("[]").find("object") != std::string::npos);
    CHECK(
        refusal(R"({"schema": "other/1", "id": "x", "title": "X", "items": []})").find("schema") !=
        std::string::npos);
    CHECK(refusal(R"({"schema": "geometryview.annotations/1", "title": "X", "items": []})")
              .find("id") != std::string::npos);
    CHECK(refusal(layerWith("") + " x").find("after") != std::string::npos);
    CHECK_FALSE(refusal(layerWith(R"({"id": "a", "title": "A",})")).empty()); // not JSON

    LayerLimits small;
    small.bytes = 64;
    CHECK(refusal(layerWith(""), small).find("bytes") != std::string::npos);
    small = {};
    small.items = 2;
    CHECK(refusal(layerWith(R"({"id": "a", "title": "A"}, {"id": "b", "title": "B"},
                               {"id": "c", "title": "C"})"),
                  small)
              .find("items") != std::string::npos);
    small = {};
    small.labels = 1;
    CHECK(refusal(layerWith(R"({"id": "a", "title": "A", "label": "x"},
                               {"id": "b", "title": "B", "label": "y"})"),
                  small)
              .find("labels") != std::string::npos);
    // A string longer than any field may be is refused where it is read, but not where it is
    // skipped: an unknown field's may be as long as the document allows.
    const std::string longText(5 * 4096 * 4, 'x');
    CHECK(refusal(layerWith(std::format(R"({{"id": "a", "title": "A", "body": "{}"}})", longText)))
              .find("longer than") != std::string::npos);
    {
        Layer layer;
        std::string error;
        CHECK(readLayer(layerWith(std::format(R"({{"id": "a", "title": "A", "future": "{}"}})",
                                              longText)),
                        layer, error));
        CHECK(layer.items.size() == 1);
    }
    // Nesting is limited before anything is built from it.
    const std::string deep = layerWith(std::format(R"({{"id": "a", "title": "A", "x": {}{}}})",
                                                   std::string(40, '['), std::string(40, ']')));
    CHECK(refusal(deep).find("deeply") != std::string::npos);
}

TEST_CASE("what breaks the rules in an item is skipped and listed, and the rest is kept") {
    const Layer layer = read(layerWith(R"(
        {"title": "No id"},
        {"id": "bad tone", "title": "Spaces in an id"},
        {"id": "t", "title": "T", "tone": "red"},
        {"id": "e", "title": "E", "emphasis": [
            {"target": {"triangles": [1, 2]}, "tone": "note"},
            {"target": {"occurrence": ["#1"], "part": "#2"}, "tone": "note"},
            {"target": {"occurrence": ["#01"]}, "tone": "note"},
            {"target": {"occurrence": ["#99999999999"]}, "tone": "note"},
            {"target": {"part": "#3", "faces": []}, "tone": "note"},
            {"target": {"names": [["a", -1]]}, "tone": "note"},
            {"target": {"part": "#4"}},
            {"target": {"part": "#5"}, "tone": "accent"}]},
        {"id": "v", "title": "V", "view": {"frame": {"min": [1, 0, 0], "max": [0, 1, 1]}}},
        {"id": "n", "title": "N", "view": {"section": [{"point": [0, 0, 0], "normal": [0, 0, 0]}]}},
        {"id": "e", "title": "Again"},
        {"id": "long", "title": ")" + std::string(121, 'x') +
                                       R"("})"));
    REQUIRE(layer.items.size() == 1);
    const Item& kept = layer.items[0];
    CHECK(kept.id == "e");
    REQUIRE(kept.emphasis.size() == 1);
    CHECK(kept.emphasis[0].target.part == 5);
    CHECK(kept.emphasis[0].index == 7); // where it was in the document
    const std::vector<std::string>& skipped = layer.skipped;
    CHECK(mentions(skipped, "items[0]: it has no id"));
    CHECK(mentions(skipped, "items[1]: its id"));
    CHECK(mentions(skipped, "Item t: its tone"));
    CHECK(mentions(skipped, "Item e, emphasis[0]: its target's form, triangles, is not one"));
    CHECK(mentions(skipped, "Item e, emphasis[1]: its target names more than one"));
    CHECK(mentions(skipped, "Item e, emphasis[2]: its occurrence"));
    CHECK(mentions(skipped, "Item e, emphasis[3]: its occurrence"));
    CHECK(mentions(skipped, "Item e, emphasis[4]: its faces"));
    CHECK(mentions(skipped, "Item e, emphasis[5]: its names"));
    CHECK(mentions(skipped, "Item e, emphasis[6]: it has no tone"));
    CHECK(mentions(skipped, "Item v: its view's frame"));
    CHECK(mentions(skipped, "Item n: its view's section"));
    CHECK(mentions(skipped, "Item e: an item before it has the same id"));
    CHECK(mentions(skipped, "Item long: its title"));
    CHECK(skipped.size() == 14);
}

TEST_CASE("shapes of every kind read, with their roles, tones and frames") {
    const Layer layer = read(layerWith(R"(
        {"id": "s", "title": "Shapes", "tone": "caution", "shapes": [
          {"kind": "point", "at": [1, 2, 3]},
          {"kind": "polyline", "points": [[0, 0, 0], [1, 0, 0], [1, 1, 0]], "closed": true,
           "role": "limit", "tone": "critical"},
          {"kind": "circle", "center": [0, 0, 5], "normal": [0, 0, 2], "radius": 4,
           "in": {"part": "#5"}},
          {"kind": "axis", "from": [0, 0, -1], "to": [0, 0, 9], "role": "feature"},
          {"kind": "box", "min": [0, 0, 0], "max": [1, 2, 3], "role": "result"},
          {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2]},
          {"kind": "dimension", "from": [0, 0, 0], "to": [10, 0, 0], "text": "10.00",
           "role": "measure", "future": 1}
        ]})"));
    REQUIRE(layer.items.size() == 1);
    CHECK(layer.skipped.empty());
    const std::vector<Shape>& shapes = layer.items[0].shapes;
    REQUIRE(shapes.size() == 7);
    CHECK(shapes[0].points == std::vector<Point>{{1, 2, 3}});
    CHECK(shapes[0].role == Role::Feature); // if absent
    CHECK_FALSE(shapes[0].tone);
    CHECK(shapes[1].points.size() == 3);
    CHECK(shapes[1].closed);
    CHECK(shapes[1].role == Role::Limit);
    CHECK(shapes[1].tone == Tone::Critical);
    CHECK(shapes[2].kind == Shape::Kind::Circle);
    CHECK(shapes[2].points[1] == Point{0, 0, 2});
    CHECK(shapes[2].radius == 4);
    REQUIRE(shapes[2].in);
    CHECK(shapes[2].in->part == 5);
    CHECK(shapes[3].kind == Shape::Kind::Axis);
    CHECK(shapes[4].points[1] == Point{1, 2, 3});
    CHECK(shapes[4].role == Role::Result);
    CHECK(shapes[5].points.size() == 3);
    CHECK(shapes[5].triangles == std::vector<u32>{0, 1, 2});
    CHECK(shapes[6].text == "10.00");
    CHECK(shapes[6].role == Role::Measure);
    for (u32 k = 0; k < shapes.size(); ++k) {
        CHECK(shapes[k].index == k);
    }
}

TEST_CASE("a shape that breaks the rules is skipped and listed, and the item kept") {
    const Layer layer = read(layerWith(R"(
        {"id": "s", "title": "Shapes", "shapes": [
          {"kind": "spline", "points": [[0, 0, 0], [1, 0, 0]]},
          {"kind": "polyline", "points": [[0, 0, 0]]},
          {"kind": "circle", "center": [0, 0, 0], "normal": [0, 0, 0], "radius": 1},
          {"kind": "circle", "center": [0, 0, 0], "normal": [0, 0, 1], "radius": 0},
          {"kind": "axis", "from": [1, 1, 1], "to": [1, 1, 1]},
          {"kind": "box", "min": [0, 0, 0], "max": [1, -1, 1]},
          {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 3]},
          {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1], "triangles": [0, 1, 2]},
          {"kind": "point", "at": [0, 0, 0], "role": "decor"},
          {"kind": "point", "at": [0, 0, 0], "in": {"part": "#5", "faces": ["#7"]}},
          {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0],
           "text": "this value is much longer than sixty-four characters, which is the most"},
          {"kind": "point"},
          {"kind": "point", "at": [0, 0, 0]}
        ]})"));
    REQUIRE(layer.items.size() == 1);
    REQUIRE(layer.items[0].shapes.size() == 1);
    CHECK(layer.items[0].shapes[0].index == 12);
    CHECK(layer.skipped.size() == 12);
    CHECK(mentions(layer.skipped, "shapes[0]: its kind, spline, is not one this viewer knows"));
    CHECK(mentions(layer.skipped, "shapes[2]: its normal is zero"));
    CHECK(mentions(layer.skipped, "shapes[4]: its from and to are the same point"));
    CHECK(mentions(layer.skipped, "shapes[6]: a triangle's index"));
    CHECK(mentions(layer.skipped, "shapes[9]: its in names faces"));
    CHECK(mentions(layer.skipped, "shapes[11]: it has no at"));
}

TEST_CASE("text given as something else is said to be not a string, not to be too long") {
    const Layer layer = read(layerWith(R"(
        {"id": "d", "title": "D", "shapes": [
          {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": 5.0},
          {"kind": "dimension", "from": [0, 0, 0], "to": [1, 0, 0], "text": ")" +
                                       std::string(65, 'x') + R"("},
          {"kind": "point", "at": [0, 0, 0]}]},
        {"id": "l", "title": "L", "label": 2},
        {"id": "b", "title": "B", "body": ["a"]},
        {"id": "t", "title": 7},
        {"id": "u", "title": ""})"));
    REQUIRE(layer.items.size() == 1);
    CHECK(layer.items[0].shapes.size() == 1);
    const std::vector<std::string>& skipped = layer.skipped;
    CHECK(mentions(skipped, "Item d, shapes[0]: its text is not a string"));
    CHECK(mentions(skipped, "Item d, shapes[1]: its text is longer than 64 characters"));
    CHECK(mentions(skipped, "Item l: its label is not a string"));
    CHECK(mentions(skipped, "Item b: its body is not a string"));
    CHECK(mentions(skipped, "Item t: its title is not a string"));
    CHECK(mentions(skipped, "Item u: its title is not 1 to 120 characters"));
    CHECK(skipped.size() == 6);
    CHECK(refusal(R"({"schema": "geometryview.annotations/1", "id": "x", "title": 1, "items": []})")
              .find("title is not a string") != std::string::npos);
}

TEST_CASE("an item's places read in order, their emphasis after its own, tagged with the place") {
    const Layer layer = read(layerWith(R"(
        {"id": "pairs", "title": "Pairs", "places": [
          {"title": "First pair", "frame": {"min": [0, 0, 0], "max": [1, 1, 1]}, "from": [0, -1, 0],
           "section": [], "emphasis": [{"target": {"part": "#5"}, "tone": "critical"}]},
          {"frame": {"min": [1, 0, 0], "max": [0, 1, 1]}},
          {"title": "No frame nor emphasis"},
          {"emphasis": [{"target": {"part": "#6"}, "tone": "caution"},
                        {"target": {"part": "#7"}}]},
          "a place"],
         "emphasis": [{"target": {"part": "#4"}, "tone": "note"}]},
        {"id": "many", "title": "Many", "places": [)" +
                                       [] {
                                           std::string places;
                                           for (int k = 0; k < 257; ++k) {
                                               places += std::string(k ? ", " : "") +
                                                         R"({"emphasis": [{"target": {"part": "#4"},
                                                             "tone": "note"}]})";
                                           }
                                           return places;
                                       }() +
                                       R"(]},
        {"id": "list", "title": "List", "places": {"frame": 1}})"));
    REQUIRE(layer.items.size() == 1);
    const Item& item = layer.items[0];
    REQUIRE(item.places.size() == 2);
    CHECK(item.places[0].title == "First pair");
    CHECK(item.places[0].index == 0);
    REQUIRE(item.places[0].view.frame);
    CHECK(item.places[0].view.from);
    CHECK(item.places[0].ownSection); // [] cuts nothing, in place of the item's own
    CHECK(item.places[0].ownEmphasis);
    CHECK(item.places[1].title.empty());
    CHECK(item.places[1].index == 3); // where it was in the document
    CHECK_FALSE(item.places[1].ownSection);
    // Its own emphasis first, though written after; then each place's, by the place kept.
    REQUIRE(item.emphasis.size() == 3);
    CHECK(item.emphasis[0].target.part == 4);
    CHECK(item.emphasis[0].place == 0);
    CHECK(item.emphasis[1].target.part == 5);
    CHECK(item.emphasis[1].place == 1);
    CHECK(item.emphasis[2].target.part == 6);
    CHECK(item.emphasis[2].place == 2);
    CHECK(item.markTone() == Tone::Critical); // the strongest it tones, its places' included
    const std::vector<std::string>& skipped = layer.skipped;
    CHECK(mentions(skipped, "Item pairs, places[1]: its frame"));
    CHECK(mentions(skipped, "Item pairs, places[2]: it has neither a frame nor emphasis"));
    CHECK(mentions(skipped, "Item pairs, places[3].emphasis[1]: it has no tone"));
    CHECK(mentions(skipped, "Item pairs, places[4]: it is not an object"));
    CHECK(mentions(skipped, "Item many: it has more than 256 places"));
    CHECK(mentions(skipped, "Item list: its places are not a list"));
    CHECK(skipped.size() == 6);
}

TEST_CASE("a layer's show is each item's but where it gives its own, wherever it comes") {
    const Layer layer = read(R"({"schema": "geometryview.annotations/1", "id": "x", "title": "X",
        "items": [
          {"id": "a", "title": "A"},
          {"id": "b", "title": "B", "show": {"overview": "everything"}},
          {"id": "c", "title": "C", "show": {"aside": "nothing", "later": 1}},
          {"id": "d", "title": "D", "show": {"overview": "summary", "aside": 2}},
          {"id": "e", "title": "E", "show": "pin"}],
        "show": {"overview": "pin", "aside": "pin"}})");
    REQUIRE(layer.items.size() == 5);
    CHECK(layer.show == Show{Overview::Pin, Aside::Pin});
    CHECK(layer.items[0].show == Show{Overview::Pin, Aside::Pin});
    CHECK(layer.items[1].show == Show{Overview::Everything, Aside::Pin});
    CHECK(layer.items[2].show == Show{Overview::Pin, Aside::Nothing});
    CHECK(layer.items[3].show == Show{Overview::Pin, Aside::Pin}); // as its layer, said so
    CHECK(layer.items[4].show == Show{Overview::Pin, Aside::Pin});
    const std::vector<std::string>& skipped = layer.skipped;
    CHECK(mentions(skipped, "Item d, show: its overview is not everything, label or pin."));
    CHECK(mentions(skipped, "Item d, show: its aside is not faded, pin or nothing."));
    CHECK(mentions(skipped, "Item e, show: it is not {overview, aside}."));
    CHECK(skipped.size() == 3);

    // None given: today's look.
    const Layer plain = read(layerWith(R"({"id": "a", "title": "A"})"));
    CHECK(plain.items[0].show == Show{});
    const Layer odd = read(layerWith(R"({"id": "a", "title": "A"})", R"("show": {"aside": "x"},)"));
    CHECK(odd.items[0].show == Show{});
    CHECK(mentions(odd.skipped, "The layer's show: its aside is not faded, pin or nothing."));
}

TEST_CASE("a detail view is read on an item's view and on a place, and its faults skip it") {
    const Layer layer = read(layerWith(R"(
        {"id": "d", "title": "D", "view": {"detail": {"at": [1, 2, 3], "size": 4}},
         "places": [{"frame": {"min": [0, 0, 0], "max": [1, 1, 1]},
                     "detail": {"at": [0, 0, 1], "size": 0.5, "letter": "B2"}},
                    {"frame": {"min": [0, 0, 0], "max": [2, 2, 2]}}]},
        {"id": "no-size", "title": "N", "view": {"detail": {"at": [1, 2, 3]}}},
        {"id": "zero", "title": "Z", "view": {"detail": {"at": [1, 2, 3], "size": 0}}},
        {"id": "letter", "title": "L", "view": {"detail": {"at": [1, 2, 3], "size": 1,
                                                           "letter": "A-1"}}},
        {"id": "place", "title": "P", "places": [{"detail": {"size": 1}}]},
        {"id": "kind", "title": "K", "view": {"detail": [1, 2, 3]}})"));
    // A place with a faulty detail view is left out, as any faulty place, and its item kept.
    REQUIRE(layer.items.size() == 2);
    CHECK(layer.items[1].id == "place");
    CHECK(layer.items[1].places.empty());
    const Item& item = layer.items[0];
    REQUIRE(item.view.detail);
    CHECK(item.view.detail->at == Point{1, 2, 3});
    CHECK(item.view.detail->size == 4.0);
    CHECK(item.view.detail->letter == "A");
    REQUIRE(item.places.size() == 2);
    REQUIRE(item.places[0].view.detail);
    CHECK(item.places[0].view.detail->letter == "B2");
    CHECK(!item.places[1].view.detail); // the item's, then
    const std::vector<std::string>& skipped = layer.skipped;
    CHECK(mentions(skipped, "Item no-size: its view's detail has no size"));
    CHECK(mentions(skipped, "Item zero: its view's detail size is not a number above 0"));
    CHECK(mentions(skipped, "Item letter: its view's detail letter is not 1 to 3 letters"));
    CHECK(mentions(skipped, "Item place, places[0]: its detail has no at"));
    CHECK(mentions(skipped, "Item kind: its view's detail is not {at, size}"));
}

TEST_CASE("an item's facts are kept as written, and its group orders the list") {
    const Layer layer = read(R"({"schema": "geometryview.annotations/1", "id": "x", "title": "X",
        "items": [
          {"id": "a", "title": "A", "group": "Load case 2", "facts": [
            {"key": "Max stress", "value": "212 MPa"}, {"key": "Safety factor", "value": 1.25},
            {"key": "Cycles", "value": 2000000}, {"key": "", "value": "x"},
            {"key": "Long", "value": "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890"},
            {"key": "Bad", "value": [1]}, {"value": 1}, "fact"]},
          {"id": "b", "title": "B"},
          {"id": "c", "title": "C", "group": "Load case 1"},
          {"id": "d", "title": "D", "group": "Load case 2"},
          {"id": "e", "title": "E", "group": ""}]})");
    REQUIRE(layer.items.size() == 5);
    CHECK(layer.items[0].facts == std::vector<Fact>{{"Max stress", "212 MPa"},
                                                    {"Safety factor", "1.25"},
                                                    {"Cycles", "2000000"}});
    const std::vector<std::string>& skipped = layer.skipped;
    CHECK(mentions(skipped, "Item a, facts[3]: its key is not 1 to 60 characters."));
    CHECK(mentions(skipped, "Item a, facts[4]: its value is longer than 120 characters."));
    CHECK(mentions(skipped, "Item a, facts[5]: its value is not a string or a number."));
    CHECK(mentions(skipped, "Item a, facts[6]: it has no key."));
    CHECK(mentions(skipped, "Item a, facts[7]: it is not an object."));
    // No group first, then each group's items, in the order the groups first came.
    CHECK(layer.order == std::vector<u32>{1, 4, 0, 3, 2});
    CHECK(layer.listed(2) == 0);
    CHECK(layer.placeInList(2) == 4);

    // More than 32 facts, a group too long, or facts not a list: the item is skipped.
    std::string many;
    for (int i = 0; i < 33; ++i) {
        many += std::format(R"({}{{"key": "k{}", "value": {}}})", i == 0 ? "" : ", ", i, i);
    }
    const Layer refused = read(layerWith(std::format(R"(
        {{"id": "a", "title": "A", "facts": [{}]}},
        {{"id": "b", "title": "B", "group": "0123456789012345678901234567890123456789012345678901234567890"}},
        {{"id": "c", "title": "C", "facts": {{"key": "k", "value": 1}}}},
        {{"id": "d", "title": "D"}})",
                                                     many)));
    REQUIRE(refused.items.size() == 1);
    CHECK(mentions(refused.skipped, "Item a: it has more than 32 facts."));
    CHECK(mentions(refused.skipped, "Item b: its group is longer than 60 characters."));
    CHECK(mentions(refused.skipped, "Item c: its facts are not a list."));
    // Without groups the list keeps the document's order.
    CHECK(refused.order == std::vector<u32>{0});
}

TEST_CASE("a layer whose shapes have more than the most points is refused whole") {
    LayerLimits limits;
    limits.shapeVertices = 5;
    const std::string error = refusal(layerWith(R"(
        {"id": "a", "title": "A", "shapes": [
          {"kind": "polyline", "points": [[0, 0, 0], [1, 0, 0], [2, 0, 0]]}]},
        {"id": "b", "title": "B", "shapes": [
          {"kind": "polyline", "points": [[0, 0, 0], [1, 0, 0], [2, 0, 0]]}]})"),
                                      limits);
    CHECK(error.find("more than 5 points") != std::string::npos);
}

TEST_CASE("a layer made for another version of the file says so") {
    FileFacts file{"rig.step", 1234, std::array<u8, 16>{}};
    Layer layer = read(layerWith("", R"("model": {"name": "rig.step", "bytes": 1234},)"));
    CHECK_FALSE(madeForAnother(layer, file));
    file.bytes = 1235;
    CHECK(madeForAnother(layer, file));
    file.bytes.reset(); // a size not known is not judged by
    CHECK_FALSE(madeForAnother(layer, file));
    file.bytes = 1234;
    layer = read(layerWith("", R"("model": {"name": "rig.step",
                                   "hash": "00000000000000000000000000000001"},)"));
    CHECK(madeForAnother(layer, file));
    file.hash.reset(); // a file whose hash is not known yet is not judged by it
    CHECK_FALSE(madeForAnother(layer, file));
    file.name = "other.step";
    CHECK(madeForAnother(layer, file));
    CHECK_FALSE(madeForAnother(read(layerWith("")), file)); // no model: the file shown
}

TEST_CASE("a layer's targets resolve against the file, or the report says why") {
    const Rig rig;
    const Addresses addresses(rig.view);
    const Layer layer = read(layerWith(R"(
        {"id": "a", "title": "A", "emphasis": [
            {"target": {"occurrence": ["#1", "#11", "#21"]}, "tone": "caution"},
            {"target": {"names": ["rig", "arm"]}, "tone": "note"},
            {"target": {"names": ["rig", ["arm", 0], "pin"]}, "tone": "note"},
            {"target": {"part": "#5"}, "tone": "partner"},
            {"target": {"occurrence": ["#1", "#12"]}, "tone": "note"}]})"));
    const Report report = resolveLayer(layer, addresses, false);
    REQUIRE(report.outcomes.size() == 5);
    CHECK(report.outcomes[0].resolution.nodes == std::vector<u32>{4});
    CHECK(report.outcomes[1].resolution.status == Status::Ambiguous);
    CHECK(report.outcomes[1].resolution.count == 2);
    CHECK(report.outcomes[2].resolution.nodes == std::vector<u32>{2});
    CHECK(report.outcomes[3].resolution.nodes == std::vector<u32>{2, 4});
    CHECK(report.outcomes[4].resolution.status == Status::Missing);
    CHECK(report.outcomes[4].resolution.step == 1);
    CHECK(report.count(Status::Ok) == 3);
    CHECK(report.count(Status::Missing) == 1);
    // Made for another version, what does not resolve is stale.
    const Report stale = resolveLayer(layer, addresses, true);
    CHECK(stale.stale);
    CHECK(stale.count(Status::Stale) == 1);
    CHECK(stale.count(Status::Ok) == 3);
}

TEST_CASE("a layer of a hundred thousand items reads within the budget") {
    std::string items;
    for (int i = 0; i < 100000; ++i) {
        items += std::format(R"({}{{"id": "i{}", "title": "Item {}", "emphasis": [{{"target":
                             {{"occurrence": ["#1", "#{}"]}}, "tone": "caution"}}]}})",
                             i == 0 ? "" : ",", i, i, 10 + i);
    }
    const std::string text = layerWith(items);
    // The best of three, so a moment when the machine is busy does not count.
    double elapsed = 1e9;
    for (int run = 0; run < 3; ++run) {
        Layer layer;
        std::string error;
        const double start = nowSeconds();
        REQUIRE(readLayer(text, layer, error));
        elapsed = std::min(elapsed, nowSeconds() - start);
        CHECK(layer.items.size() == 100000);
    }
    const double perMegabyte = elapsed / (double(text.size()) / 1e6);
    MESSAGE(std::format("read {:.1f} MB of layer in {:.1f} ms, {:.2f} ms a MB",
                        double(text.size()) / 1e6, elapsed * 1e3, perMegabyte * 1e3));
#if defined(NDEBUG) && !GEO_SANITIZED
    // ADR 0020's budget: a megabyte in 8 ms natively, 20 in WebAssembly.
    CHECK(perMegabyte < (sizeof(void*) == 4 ? 0.020 : 0.008));
#endif
}
