// What the shown layers tone, composed for the renderer (ADR 0020, decisions 5 and 9): the stronger
// tone wins wherever two meet, whatever the order of items or layers; a face is as strong as its
// part; nothing unresolved is toned; and each report lists the targets that overlap earlier ones.
#include "base/json.h"
#include "base/time.h"
#include "cache/blob_writer.h"
#include "kit/emphasis.h"
#include "scene/segment.h"

#include <doctest/doctest.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <format>
#include <set>
#include <string>
#include <vector>

#if defined(GEO_TEST_WORKER_PATH)
#include "drive_fixture.h"
#endif

using namespace geo;
using namespace geo::annotate;
using namespace geo::kit;

namespace {

// A cache file opened into a scene, as a viewer opens one.
void openInto(const std::string& path, scene::Scene& scene) {
    const int fd = open(path.c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    std::string error;
    const bool opened = scene::openCacheFile(fd, segments, error);
    close(fd);
    REQUIRE_MESSAGE(opened, error);
    scene::Document& document = scene.document(scene.addDocument());
    for (std::shared_ptr<scene::Segment>& segment : segments) {
        REQUIRE_MESSAGE(document.add(std::move(segment), error), error);
    }
}

// A model written as a cache file and opened into a scene.
void openModel(const import::ModelData& data, scene::Scene& scene) {
    char path[] = "/tmp/geoemphasisXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    {
        import::BlobStream stream(fd, nullptr);
        REQUIRE(stream.writeModel(data));
        REQUIRE(stream.finish({}));
    }
    close(fd);
    openInto(path, scene);
    unlink(path);
}

// A tree node of `parent`, named, over the occurrences [first, end).
format::NodeRecord node(import::ModelData& data, u32 parent, u32 first, u32 end,
                        const std::string& name, format::NodeKind kind) {
    format::NodeRecord row{};
    row.parent = parent;
    row.subtreeEnd = u32(data.nodes.size()) + 1;
    row.firstOccurrence = first;
    row.occurrenceEnd = end;
    row.nameOffset = u32(data.strings.size());
    row.nameLength = u32(name.size());
    row.kind = u32(kind);
    data.strings += name;
    return row;
}

std::string layerText(std::string_view id, std::string_view items) {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "{}", "title": "T",
                          "items": [{}]}})",
                       id, items);
}

std::string item(std::string_view id, std::string_view target, std::string_view tone) {
    return std::format(
        R"({{"id": "{}", "title": "T", "emphasis": [{{"target": {}, "tone": "{}"}}]}})", id, target,
        tone);
}

json::Value parsed(const std::optional<LayerSet::Reported>& reported) {
    REQUIRE(reported.has_value());
    json::Value report;
    std::string error;
    REQUIRE_MESSAGE(json::parse(reported->json, report, error), error);
    return report;
}

// The items a report lists as overlapping, by id.
[[maybe_unused]] std::vector<std::string> overlapping(const json::Value& report) {
    std::vector<std::string> ids;
    for (usize i = 0; i < report["overlaps"].size(); ++i) {
        ids.push_back(report["overlaps"][i]["item"].asString());
    }
    return ids;
}

} // namespace

TEST_CASE("nothing shown composes to nothing") {
    const scene::Scene scene;
    const LayerSet layers;
    CHECK(compose(layers, scene).empty());
}

#if defined(GEO_TEST_WORKER_PATH)

namespace {

// The drive's six boxes, opened as a viewer opens them.
struct Drive {
    std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
    scene::Scene scene;
    std::vector<OpenFile> files{{{"drive.step", std::nullopt, std::nullopt}, true}};

    Drive() { openInto(blob, scene); }
    ~Drive() { unlink(blob.c_str()); }

    // The occurrence of the part called `name`.
    u32 occurrence(std::string_view name) const {
        const format::SegmentView& model = scene.document(0).model();
        for (const format::NodeRecord& node : model.nodes) {
            if (std::string_view(model.strings.data() + node.nameOffset, node.nameLength) == name) {
                return node.firstOccurrence;
            }
        }
        FAIL("no part ", name);
        return 0;
    }
};

std::string part(std::string_view name) {
    return std::format(R"({{"names": ["drive", "{}"]}})", name);
}

std::string housingFace(usize face) {
    return std::format(R"({{"names": ["drive", "housing"], "faces": ["{}"]}})",
                       test::housingFaces()[face]);
}

} // namespace

TEST_CASE("each part takes its tone, a face its own, and nothing else is toned") {
    Drive drive;
    LayerSet layers;
    const json::Value report = parsed(layers.set(test::driveTones(), drive.files, drive.scene));
    CHECK(report["targets"]["ok"].asNumber() == 7);
    CHECK(report["overlaps"].size() == 0);

    const Composed composed = compose(layers, drive.scene);
    REQUIRE(composed.tones.size() == drive.scene.occurrenceCount());
    CHECK(composed.tones[drive.occurrence("Stator_Core")] == toneCode(Tone::Critical));
    CHECK(composed.tones[drive.occurrence("winding")] == toneCode(Tone::Caution));
    CHECK(composed.tones[drive.occurrence("Magnet 1")] == toneCode(Tone::Accent));
    CHECK(composed.tones[drive.occurrence("widget")] == toneCode(Tone::Note));
    CHECK(composed.tones[drive.occurrence("gizmo")] == toneCode(Tone::Partner));
    const u32 housing = drive.occurrence("housing");
    CHECK(composed.tones[housing] == 0); // quiet, but for two faces
    REQUIRE(composed.faceTones.size() == 2);
    CHECK(composed.faceTones[0].occurrence == housing);
    CHECK(composed.faceTones[1].occurrence == housing);
    CHECK(composed.faceTones[0].face != composed.faceTones[1].face);
    const std::multiset<u8> faceTones = {composed.faceTones[0].tone, composed.faceTones[1].tone};
    CHECK(faceTones == std::multiset<u8>{toneCode(Tone::Critical), toneCode(Tone::Reference)});
}

TEST_CASE("at a place that gives tones only those show; elsewhere all an item's, places' too") {
    Drive drive;
    LayerSet layers;
    const std::string items = std::format(R"(
        {{"id": "pairs", "title": "Pairs", "emphasis": [{{"target": {}, "tone": "note"}}],
          "places": [
            {{"title": "Winding", "emphasis": [{{"target": {}, "tone": "critical"}}]}},
            {{"frame": {{"min": [0, 0, 0], "max": [1, 1, 1]}}}}]}},
        {{"id": "other", "title": "Other", "emphasis": [{{"target": {}, "tone": "accent"}}]}})",
                                          part("Stator_Core"), part("winding"), part("gizmo"));
    const json::Value report = parsed(layers.set(layerText("p", items), drive.files, drive.scene));
    CHECK(report["targets"]["ok"].asNumber() == 3);
    CHECK(report["overlaps"].size() == 0);
    const u32 stator = drive.occurrence("Stator_Core"), winding = drive.occurrence("winding"),
              gizmo = drive.occurrence("gizmo");
    const u8 note = toneCode(Tone::Note), critical = toneCode(Tone::Critical);
    const auto tones = [&](const Focus* focus) {
        const Composed composed = compose(layers, drive.scene, focus);
        REQUIRE(composed.tones.size() == drive.scene.occurrenceCount());
        return std::array{composed.tones[stator], composed.tones[winding], composed.tones[gizmo]};
    };
    // Before it is focused, and focused whole: all it tones, beside the rest.
    CHECK(tones(nullptr) == std::array<u8, 3>{note, critical, toneCode(Tone::Accent)});
    const Focus whole{0, 0, -1};
    CHECK(tones(&whole) == std::array<u8, 3>{note, critical, 0});
    // At the place that gives its own: those alone.
    const Focus first{0, 0, 0};
    CHECK(tones(&first) == std::array<u8, 3>{0, critical, 0});
    // At a place that only frames: all it tones, as whole.
    const Focus second{0, 0, 1};
    CHECK(tones(&second) == std::array<u8, 3>{note, critical, 0});
}

TEST_CASE("an item whose overview is less than everything tones only once it is focused") {
    Drive drive;
    LayerSet layers;
    const std::string items = std::format(
        R"({{"id": "kept", "title": "Kept", "show": {{"overview": "label"}},
             "emphasis": [{{"target": {}, "tone": "critical"}}]}},
           {{"id": "open", "title": "Open", "emphasis": [{{"target": {}, "tone": "note"}}]}})",
        part("Stator_Core"), part("winding"));
    parsed(layers.set(layerText("d", items), drive.files, drive.scene));
    const u32 stator = drive.occurrence("Stator_Core"), winding = drive.occurrence("winding");
    const Composed idle = compose(layers, drive.scene);
    CHECK(idle.tones[stator] == 0);
    CHECK(idle.tones[winding] == toneCode(Tone::Note));
    const Focus kept{0, 0};
    const Composed focused = compose(layers, drive.scene, &kept);
    CHECK(focused.tones[stator] == toneCode(Tone::Critical));
    CHECK(focused.tones[winding] == 0);
}

TEST_CASE("the stronger tone wins wherever two meet, whatever the order") {
    Drive drive;
    const std::string a = item("a", part("winding"), "caution");
    const std::string b = item("b", part("winding"), "critical");
    const std::string c = item("c", R"({"names": ["drive"]})", "note"); // the whole drive

    LayerSet forward, backward;
    const json::Value one =
        parsed(forward.set(layerText("x", a + "," + b + "," + c), drive.files, drive.scene));
    const json::Value two =
        parsed(backward.set(layerText("x", c + "," + b + "," + a), drive.files, drive.scene));
    const Composed composed = compose(forward, drive.scene);
    CHECK(composed == compose(backward, drive.scene));
    CHECK(composed.tones[drive.occurrence("winding")] == toneCode(Tone::Critical));
    CHECK(composed.tones[drive.occurrence("gizmo")] == toneCode(Tone::Note));
    CHECK(composed.tones[drive.occurrence("housing")] == toneCode(Tone::Note));
    // Each target over one before it is listed: b over a, the drive over both; or, the other way
    // round, b over the drive and a over both.
    CHECK(overlapping(one) == std::vector<std::string>{"b", "c"});
    CHECK(overlapping(two) == std::vector<std::string>{"b", "a"});

    // Two layers, shown in either order.
    const std::string p = layerText("p", item("gizmo", part("gizmo"), "critical"));
    const std::string q = layerText("q", item("gizmo", part("gizmo"), "caution") + "," +
                                             item("widget", part("widget"), "note"));
    LayerSet first, second;
    CHECK(overlapping(parsed(first.set(p, drive.files, drive.scene))).empty());
    CHECK(overlapping(parsed(first.set(q, drive.files, drive.scene))) ==
          std::vector<std::string>{"gizmo"});
    CHECK(overlapping(parsed(second.set(q, drive.files, drive.scene))).empty());
    CHECK(overlapping(parsed(second.set(p, drive.files, drive.scene))) ==
          std::vector<std::string>{"gizmo"});
    const Composed both = compose(first, drive.scene);
    CHECK(both == compose(second, drive.scene));
    CHECK(both.tones[drive.occurrence("gizmo")] == toneCode(Tone::Critical));
    CHECK(both.tones[drive.occurrence("widget")] == toneCode(Tone::Note));

    // Taken away, a layer's tones go with it.
    first.clear("p");
    CHECK(compose(first, drive.scene).tones[drive.occurrence("gizmo")] == toneCode(Tone::Caution));
}

TEST_CASE("a face is as strong as its part, and overlaps it") {
    Drive drive;
    LayerSet layers;
    const json::Value report =
        parsed(layers.set(layerText("f", item("top", housingFace(1), "reference") + "," +
                                             item("whole", part("housing"), "caution") + "," +
                                             item("front", housingFace(2), "critical") + "," +
                                             item("top-again", housingFace(1), "accent")),
                          drive.files, drive.scene));
    // The whole housing meets the top before it; the front and the top again meet the whole.
    CHECK(overlapping(report) == std::vector<std::string>{"whole", "front", "top-again"});
    const Composed composed = compose(layers, drive.scene);
    const u32 housing = drive.occurrence("housing");
    CHECK(composed.tones[housing] == toneCode(Tone::Caution));
    REQUIRE(composed.faceTones.size() == 2); // one entry a face
    const std::multiset<u8> tones = {composed.faceTones[0].tone, composed.faceTones[1].tone};
    // The top: accent over reference, and caution over both. The front: critical.
    CHECK(tones == std::multiset<u8>{toneCode(Tone::Caution), toneCode(Tone::Critical)});
}

TEST_CASE("what doesn't resolve is never toned") {
    Drive drive;
    LayerSet layers;
    const json::Value report =
        parsed(layers.set(layerText("n", item("gone", part("nothing"), "critical") + "," +
                                             item("faces",
                                                  R"({"names": ["drive", "gizmo"],
                                                      "faces": ["#1"]})",
                                                  "critical")),
                          drive.files, drive.scene));
    CHECK(report["targets"]["ok"].asNumber() == 0);
    CHECK(compose(layers, drive.scene).empty());
}

#endif

TEST_CASE("composing tones over a million parts keeps within its budget") {
    // As the 1M stress rack is: a root, a thousand racks, each with a thousand bolts.
    constexpr u32 kRacks = 1000, kBolts = 1000;
    import::ModelData data;
    data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 6, 0});
    data.nodes.push_back(
        node(data, format::kNoParent, 0, kRacks * kBolts, "root", format::NodeKind::Assembly));
    data.nodes[0].subtreeEnd = 1 + kRacks * (1 + kBolts);
    for (u32 r = 0; r < kRacks; ++r) {
        const u32 rack = u32(data.nodes.size());
        data.nodes.push_back(node(data, 0, r * kBolts, (r + 1) * kBolts, std::format("r{}", r),
                                  format::NodeKind::Assembly));
        data.nodes[rack].subtreeEnd = rack + 1 + kBolts;
        for (u32 b = 0; b < kBolts; ++b) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, float(b), float(r), 0};
            occurrence.node = u32(data.nodes.size());
            data.occurrences.push_back(occurrence);
            data.nodes.push_back(node(data, rack, r * kBolts + b, r * kBolts + b + 1,
                                      std::format("b{}", b), format::NodeKind::Part));
        }
    }
    scene::Scene scene;
    openModel(data, scene);
    REQUIRE(scene.occurrenceCount() == kRacks * kBolts);

    // Every tone at once: the whole rack, a rack in ten of each tone, and ten thousand bolts.
    const char* tones[] = {"critical", "caution", "accent", "note", "partner", "reference"};
    std::string items = item("all", R"({"names": ["root"]})", "reference");
    for (u32 i = 0; i < 10000; ++i) {
        const u32 rack = (i * 7919u) % kRacks;
        const std::string target =
            i % 100 == 0 ? std::format(R"({{"names": ["root", "r{}"]}})", rack)
                         : std::format(R"({{"names": ["root", "r{}", "b{}"]}})", rack, i % kBolts);
        items += "," + item(std::format("i{}", i), target, tones[i % 6]);
    }
    LayerSet layers;
    const std::vector<OpenFile> files{{{"rack.step", std::nullopt, std::nullopt}, true}};
    const json::Value report = parsed(layers.set(layerText("rack", items), files, scene));
    CHECK(report["targets"]["ok"].asNumber() == 10001);

    double best = 1e9;
    Composed composed;
    for (int run = 0; run < 5; ++run) {
        const double start = nowSeconds();
        composed = compose(layers, scene);
        best = std::min(best, nowSeconds() - start);
    }
    REQUIRE(composed.tones.size() == kRacks * kBolts);
    // The plain answer: each target's tone over its range, the stronger kept.
    std::vector<u8> expected(kRacks * kBolts, toneCode(Tone::Reference));
    for (u32 i = 0; i < 10000; ++i) {
        const u32 rack = (i * 7919u) % kRacks;
        const u32 first = i % 100 == 0 ? rack * kBolts : rack * kBolts + i % kBolts;
        const u32 end = i % 100 == 0 ? first + kBolts : first + 1;
        const u8 code = u8(i % 6 + 1);
        for (u32 o = first; o < end; ++o) {
            expected[o] = std::min(expected[o], code);
        }
    }
    CHECK(composed.tones == expected);
    MESSAGE(std::format("composed 10,001 targets over a million parts in {:.2f} ms", best * 1e3));
#if defined(NDEBUG) && !GEO_SANITIZED
    CHECK(best < 0.002);
#endif
}

TEST_CASE("focusing an item over a million parts keeps within its budget") {
    // A rack of a thousand racks of a thousand bolts; the item names one rack and ten bolts, and
    // the rest goes to glass: composed, your state copied, and the context written.
    constexpr u32 kRacks = 1000, kBolts = 1000;
    import::ModelData data;
    data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 6, 0});
    data.nodes.push_back(
        node(data, format::kNoParent, 0, kRacks * kBolts, "root", format::NodeKind::Assembly));
    data.nodes[0].subtreeEnd = 1 + kRacks * (1 + kBolts);
    for (u32 r = 0; r < kRacks; ++r) {
        const u32 rack = u32(data.nodes.size());
        data.nodes.push_back(node(data, 0, r * kBolts, (r + 1) * kBolts, std::format("r{}", r),
                                  format::NodeKind::Assembly));
        data.nodes[rack].subtreeEnd = rack + 1 + kBolts;
        for (u32 b = 0; b < kBolts; ++b) {
            format::OccurrenceRecord occurrence{};
            occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, float(b), float(r), 0};
            occurrence.node = u32(data.nodes.size());
            data.occurrences.push_back(occurrence);
            data.nodes.push_back(node(data, rack, r * kBolts + b, r * kBolts + b + 1,
                                      std::format("b{}", b), format::NodeKind::Part));
        }
    }
    scene::Scene scene;
    openModel(data, scene);
    std::string items = item("rack", R"({"names": ["root", "r500"]})", "critical");
    for (u32 b = 0; b < 10; ++b) {
        items +=
            "," + item(std::format("bolt{}", b),
                       std::format(R"({{"names": ["root", "r{}", "b{}"]}})", b * 97, b), "note");
    }
    LayerSet layers;
    const std::vector<OpenFile> files{{{"rack.step", std::nullopt, std::nullopt}, true}};
    CHECK(parsed(layers.set(layerText("rack", items), files, scene))["targets"]["ok"].asNumber() ==
          11);
    model::FaceState own;
    own.resize(scene.faceCounts());
    own.set({7, model::Target::kWholeOccurrence}, kStateHidden, true);

    const Presentation glass{.focused = true, .context = Context::Glass, .reveal = true};
    const Focus focus{0, 0};
    double best = 1e9;
    model::FaceState shown;
    for (int run = 0; run < 5; ++run) {
        const double start = nowSeconds();
        const Composed composed = compose(layers, scene, &focus);
        REQUIRE(needsCopy(own, composed, glass));
        shown = own;
        present(shown, composed, glass);
        best = std::min(best, nowSeconds() - start);
    }
    MESSAGE(std::format("focused one rack of a million parts in {:.2f} ms", best * 1e3));
    // The rack it names is drawn as it was; everything else is glass, and your state is untouched.
    const std::span<const OccurrenceState> words = shown.occurrenceWords();
    CHECK((words[500 * kBolts].flags & kStateGhost) == 0);
    CHECK((words[500 * kBolts + 999].flags & kStateGhost) == 0);
    CHECK((words[0].flags & kStateGhost) != 0);
    CHECK((words[7].flags & (kStateGhost | kStateHidden)) == (kStateGhost | kStateHidden));
    CHECK(std::count_if(words.begin(), words.end(), [](const OccurrenceState& word) {
              return (word.flags & kStateGhost) == 0;
          }) == kBolts);
    CHECK((own.occurrenceWords()[0].flags & kStateGhost) == 0);
#if defined(NDEBUG) && !GEO_SANITIZED
    CHECK(best < 0.005);
#endif
}

TEST_CASE("the renderer is given a copy of your state only when a presentation changes it") {
    model::FaceState own;
    const u32 faces[] = {4, 4, 4};
    own.resize(faces);
    Composed composed;
    const Presentation none{};
    const Presentation quiet{.focused = true, .context = Context::Quiet, .reveal = true};
    const Presentation glass{.focused = true, .context = Context::Glass, .reveal = true};
    const Presentation kept{.focused = true, .context = Context::Quiet, .reveal = false};
    CHECK(!needsCopy(own, composed, none));
    CHECK(!needsCopy(own, composed, glass)); // a focus that names nothing changes nothing

    composed.tones = {0, toneCode(Tone::Caution), 0};
    CHECK(!needsCopy(own, composed, none)); // part tones are looks, not state
    CHECK(!needsCopy(own, composed, quiet));
    CHECK(needsCopy(own, composed, glass));
    // Something it names hidden by you: shown for the focus, unless the item keeps it hidden.
    own.set({1, model::Target::kWholeOccurrence}, kStateHidden, true);
    CHECK(needsCopy(own, composed, quiet));
    CHECK(!needsCopy(own, composed, kept));
    own.set({1, model::Target::kWholeOccurrence}, kStateHidden, false);
    own.set({0, model::Target::kWholeOccurrence}, kStateHidden, true); // not named
    CHECK(!needsCopy(own, composed, quiet));

    composed.faceTones = {{2, 1, toneCode(Tone::Note)}};
    CHECK(needsCopy(own, composed, none)); // face tones live in a copy's face bytes
}

TEST_CASE("a malformed file's crossing ranges are toned within it") {
    // Depth-first order promises nested ranges, but a cache file is not trusted to keep it: here
    // b's occurrences start inside a's and end past them.
    import::ModelData data;
    data.definitions.push_back({{0, 0, 0}, {1, 1, 1}, 6, 0});
    data.nodes.push_back(node(data, format::kNoParent, 0, 4, "root", format::NodeKind::Assembly));
    data.nodes[0].subtreeEnd = 3;
    data.nodes.push_back(node(data, 0, 0, 3, "a", format::NodeKind::Part));
    data.nodes.push_back(node(data, 0, 2, 4, "b", format::NodeKind::Part));
    for (u32 o = 0; o < 4; ++o) {
        format::OccurrenceRecord occurrence{};
        occurrence.transform = {1, 0, 0, 0, 1, 0, 0, 0, 1, float(o), 0, 0};
        occurrence.node = o < 2 ? 1 : 2;
        data.occurrences.push_back(occurrence);
    }
    scene::Scene scene;
    openModel(data, scene);
    LayerSet layers;
    const std::vector<OpenFile> files{{{"bad.step", std::nullopt, std::nullopt}, true}};
    const json::Value report = parsed(
        layers.set(layerText("x", item("a", R"({"names": ["root", "a"]})", "critical") + "," +
                                      item("b", R"({"names": ["root", "b"]})", "note")),
                   files, scene));
    CHECK(report["targets"]["ok"].asNumber() == 2);
    const Composed composed = compose(layers, scene);
    REQUIRE(composed.tones.size() == 4);
    CHECK(composed.tones[0] == toneCode(Tone::Critical));
    CHECK(composed.tones[1] == toneCode(Tone::Critical));
    for (const u8 tone : composed.tones) {
        CHECK((tone == toneCode(Tone::Critical) || tone == toneCode(Tone::Note)));
    }
}
