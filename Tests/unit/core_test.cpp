// The engine core driven as a platform drives it, through a fake renderer and a fake host that
// record what they are asked. Runs natively and as WebAssembly, since the core is portable.
#include "base/json.h"
#include "cache/blob_writer.h"
#include "core/core.h"
#include "import.h"
#include "scene/segment.h"

#include <doctest/doctest.h>
#include <unistd.h>

#if defined(GEO_TEST_WORKER_PATH)
#include "drive_fixture.h"

#include <fcntl.h>
#endif

#include <algorithm>
#include <format>
#include <functional>
#include <string>
#include <vector>

using namespace geo;
using format::NodeKind;

namespace {

class FakeRenderer final : public render::Backend {
public:
    void syncScene(const scene::Scene&) override { ++sceneSyncs; }
    void syncState(const model::FaceState& state) override {
        words.assign(state.occurrenceWords().begin(), state.occurrenceWords().end());
        faceBytes.assign(state.faceBytes().begin(), state.faceBytes().end());
    }
    void setStyle(const StyleUniforms& style, bool) override { toneLooks = style.toneLooks; }
    void syncLooks(std::span<const u16> lookOf, std::span<const u32> palette) override {
        looks.assign(lookOf.begin(), lookOf.end());
        paletteTexels = palette.size();
    }
    void setShellGroups(std::span<const u32>) override {}
    void setReducedDetail(bool reduced) override { reducedDetail = reduced; }
    void setTriangleLines(bool shown) override { triangleLines = shown; }
    u64 sceneTriangles() const override { return 0; }
    u64 sceneEdgeSegments() const override { return 0; }
    void resize(u32 w, u32 h) override {
        width = w;
        height = h;
    }
    float glyphAdvance() const override { return 16.0f; }
    std::optional<render::PixelHit> readPixel(int, int,
                                              const render::DepthDecoder&) const override {
        return std::nullopt;
    }
    render::OccurrenceIds renderOccurrenceIds(const render::ViewState&, u32 size) override {
        return {std::vector<u32>(usize(size) * size), std::vector<u32>(usize(size) * size)};
    }
    // As the browser's renderer does when `deferIds` is set: ids arrive when the test delivers
    // them, frames later.
    void requestOccurrenceIds(const render::ViewState& view, u32 size,
                              std::function<void(render::OccurrenceIds)> done) override {
        if (!deferIds) {
            done(renderOccurrenceIds(view, size));
            return;
        }
        pendingIds.push_back(
            [this, view, size, done = std::move(done)] { done(renderOccurrenceIds(view, size)); });
    }
    // Delivers the oldest `count` requests, or all of them.
    void deliverIds(usize count = ~usize(0)) {
        count = std::min(count, pendingIds.size());
        std::vector<std::function<void()>> arriving(pendingIds.begin(),
                                                    pendingIds.begin() + std::ptrdiff_t(count));
        pendingIds.erase(pendingIds.begin(), pendingIds.begin() + std::ptrdiff_t(count));
        for (const std::function<void()>& deliver : arriving) {
            deliver();
        }
    }
    bool deferIds = false;
    std::vector<std::function<void()>> pendingIds;
    std::vector<u8> renderOffscreen(const render::ViewState&, const render::Overlay* overlay) override {
        ++offscreenRenders;
        offscreenOverlay = overlay != nullptr && overlay->visible;
        return std::vector<u8>(usize(width) * height * 4);
    }

    // What the renderer was last given to draw.
    std::vector<OccurrenceState> words;
    std::vector<u8> faceBytes;
    std::vector<u16> looks;
    usize paletteTexels = 0;
    u32 toneLooks = 0;
    u32 sceneSyncs = 0, offscreenRenders = 0, width = 0, height = 0;
    bool reducedDetail = false;
    bool triangleLines = false;
    bool offscreenOverlay = false; // whether the last offscreen render had a visible overlay
};

class FakeHost final : public engine::Host {
public:
    double now() const override { return time; }
    bool reduceMotion() const override { return true; } // flights land at once
    void runFrames(bool running) override { framesRunning = running; }
    void scheduleRefinement(double delaySeconds) override {
        refinementDelays.push_back(delaySeconds);
    }
    void startImport(u64 token, const std::string& path) override {
        imports.push_back({token, path});
    }
    void startRefinement(u64 token, const std::string&, u32 level, std::vector<u32>) override {
        refinements.push_back({token, level});
    }
    void cancelImport(u64 token) override { cancelled.push_back(token); }
    void cancelRefinement() override {}
    void evictCache(std::vector<std::string> keep) override { evictions.push_back(keep); }
    void emit(const GeoEvent& event) override {
        events.push_back(event.kind);
        messages.push_back(event.message);
    }
    void publishModel(u32 document, std::shared_ptr<scene::Segment> model) override {
        models.resize(std::max<usize>(models.size(), document + 1));
        models[document] = std::move(model);
    }
    void clearModels() override { models.clear(); }
    void publishSwatches(std::vector<u32> swatches, std::vector<u32>) override {
        swatchCount = u32(swatches.size());
    }
    void publishNodeStates(std::vector<std::vector<model::NodeVisibility>> states) override {
        nodeStates = std::move(states);
    }
    void publishSummary(const engine::Summary& counts) override { summary = counts; }

    bool saw(GeoEventKind kind) const {
        return std::find(events.begin(), events.end(), kind) != events.end();
    }

    double time = 100.0;
    bool framesRunning = false;
    std::vector<double> refinementDelays;
    std::vector<std::pair<u64, std::string>> imports;
    std::vector<std::pair<u64, u32>> refinements;
    std::vector<u64> cancelled;
    std::vector<std::vector<std::string>> evictions;
    std::vector<GeoEventKind> events;
    std::vector<std::string> messages;
    std::vector<std::shared_ptr<scene::Segment>> models;
    std::vector<std::vector<model::NodeVisibility>> nodeStates;
    engine::Summary summary;
    u32 swatchCount = 0;
};

format::NodeRecord node(u32 parent, u32 end, u32 first, u32 last, NodeKind kind) {
    return {parent, end, first, last, 0, 0, u32(kind), 0};
}

// A cache file's segments for the interaction test's rig: part A with two bodies, part B with one,
// each a unit box. Nodes: 0 the root, 1 part A, 2 and 3 its bodies, 4 part B.
std::vector<std::shared_ptr<scene::Segment>> rigSegments() {
    import::ModelData model;
    model.definitions = {{{0, 0, 0}, {1, 1, 1}, 3, 0}, {{0, 0, 0}, {1, 1, 1}, 5, 0}};
    model.occurrences = {{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}, 0, 2, 0, 0},
                         {{1, 0, 0, 0, 1, 0, 0, 0, 1, 10, 0, 0}, 1, 3, 0, 0},
                         {{1, 0, 0, 0, 1, 0, 0, 0, 1, 20, 0, 0}, 0, 4, 0, 0}};
    model.nodes = {node(format::kNoParent, 5, 0, 3, NodeKind::Assembly),
                   node(0, 4, 0, 2, NodeKind::Part), node(1, 3, 0, 1, NodeKind::Body),
                   node(1, 4, 1, 2, NodeKind::Body), node(0, 5, 2, 3, NodeKind::Part)};
    char path[] = "/tmp/geocoreXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::BlobStream stream(fd, nullptr);
    REQUIRE(stream.writeModel(model));
    REQUIRE(stream.finish({}));
    std::vector<std::shared_ptr<scene::Segment>> segments;
    std::string error;
    REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
    close(fd);
    unlink(path);
    return segments;
}

// A cache file with geometry: two triangles, as the STL importer writes them.
std::vector<std::shared_ptr<scene::Segment>> meshSegments() {
    constexpr std::string_view stl = "solid s\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
                                     "vertex 1 0 0\nvertex 1 1 0\nvertex 0 1 0\nendsolid s\n";
    char path[] = "/tmp/geocoremeshXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::ImportResult result;
    std::string error;
    REQUIRE(import::importMesh({reinterpret_cast<const u8*>(stl.data()), stl.size()}, fd, nullptr,
                               result, error));
    std::vector<std::shared_ptr<scene::Segment>> segments;
    REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
    close(fd);
    unlink(path);
    return segments;
}

struct Rig {
    FakeRenderer renderer;
    FakeHost host;
    engine::Core core{renderer, host};

    // Opens the rig as a platform would: the import starts, its segments arrive, it finishes.
    u64 open(bool add = false) {
        core.openFile("/models/rig.step", add);
        const u64 token = host.imports.back().first;
        for (const auto& segment : rigSegments()) {
            core.addSegment(token, segment);
        }
        core.importFinished(token, {true, false, "", "/cache/rig.geoblob"});
        return token;
    }

    // The mesh, and a second copy of it added in the same place: two parts that touch, which
    // see-through classifies as one assembly.
    void openTwoMeshes() {
        openMesh();
        openMesh(true);
    }

    u64 openMesh(bool add = false) {
        core.openFile("/models/mesh.stl", add);
        const u64 token = host.imports.back().first;
        for (const auto& segment : meshSegments()) {
            core.addSegment(token, segment);
        }
        core.importFinished(token, {true, false, "", "/cache/mesh.geoblob"});
        return token;
    }
};

} // namespace

TEST_CASE("opening a file starts its import and announces it by name") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.core.openFile("/models/rig.step", false);
    REQUIRE(rig.host.imports.size() == 1);
    CHECK(rig.host.imports[0].second == "/models/rig.step");
    CHECK(rig.host.saw(GeoEventLoading));
    CHECK(std::find(rig.host.messages.begin(), rig.host.messages.end(), "rig.step") !=
          rig.host.messages.end());
    CHECK(rig.host.framesRunning);
    CHECK(rig.renderer.width == 800);
}

TEST_CASE("a finished import publishes the tree, frames the scene and is ready") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    REQUIRE(rig.host.models.size() == 1);
    CHECK(rig.host.models[0] != nullptr);
    CHECK(rig.host.saw(GeoEventModelReady));
    CHECK(rig.host.saw(GeoEventSceneReady));
    // Freshly imported, so the cache is trimmed, sparing the file just made.
    REQUIRE(rig.host.evictions.size() == 1);
    CHECK(rig.host.evictions[0] == std::vector<std::string>{"/cache/rig.geoblob"});
    // Finer geometry waits until the view has been still a moment.
    CHECK(!rig.host.refinementDelays.empty());
}

TEST_CASE("results for a document that was replaced are ignored") {
    Rig rig;
    rig.core.openFile("/models/first.step", false);
    const u64 first = rig.host.imports.back().first;
    rig.open(); // replaces the first
    CHECK(std::find(rig.host.cancelled.begin(), rig.host.cancelled.end(), first) !=
          rig.host.cancelled.end());
    const usize events = rig.host.events.size();
    for (const auto& segment : rigSegments()) {
        rig.core.addSegment(first, segment);
    }
    rig.core.importFinished(first, {false, false, "late", ""});
    CHECK(rig.host.events.size() == events);
}

TEST_CASE("closing empties the scene, stops the import, and a file opens normally after") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    REQUIRE(rig.core.sceneFaces() > 0);
    // A second file, still importing when everything is closed.
    rig.core.openFile("/models/second.step", true);
    const u64 second = rig.host.imports.back().first;
    rig.core.close();
    CHECK(rig.core.sceneFaces() == 0);
    CHECK(!rig.core.sceneBounds().has_value());
    CHECK(rig.host.models.empty());
    CHECK(std::find(rig.host.cancelled.begin(), rig.host.cancelled.end(), second) !=
          rig.host.cancelled.end());
    CHECK(rig.host.framesRunning); // the empty view is drawn
    // What the closed import still sends changes nothing.
    const usize events = rig.host.events.size();
    for (const auto& segment : rigSegments()) {
        rig.core.addSegment(second, segment);
    }
    rig.core.importFinished(second, {true, false, "", "/cache/second.geoblob"});
    CHECK(rig.host.events.size() == events);
    CHECK(rig.core.sceneFaces() == 0);
    // Opening again works as it did the first time.
    rig.open();
    CHECK(rig.core.sceneFaces() > 0);
    REQUIRE(rig.host.models.size() == 1);
    CHECK(rig.host.models[0] != nullptr);
}

TEST_CASE("tree actions change visibility, publish it, and undo") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    rig.core.nodeAction(0, 1, GeoNodeHide); // part A, both its bodies
    REQUIRE(rig.host.nodeStates.size() == 1);
    CHECK(rig.host.nodeStates[0][1] == model::NodeVisibility::Hidden);
    CHECK(rig.host.summary.hiddenOccurrences == 2);
    CHECK(rig.host.saw(GeoEventVisibilityChanged));
    rig.core.perform(GeoActionUndo);
    CHECK(rig.host.nodeStates[0][1] == model::NodeVisibility::Shown);
    CHECK(rig.host.summary.hiddenOccurrences == 0);
    // An action on a node that does not exist is ignored.
    rig.core.nodeAction(0, 99, GeoNodeHide);
    CHECK(rig.host.summary.hiddenOccurrences == 0);
}

TEST_CASE("frames are drawn only when something changed, and the clock stops when still") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    const std::optional<engine::Frame> first = rig.core.frame();
    REQUIRE(first.has_value());
    CHECK(rig.renderer.sceneSyncs == 1);
    CHECK(first->view.uniforms.viewport.x == doctest::Approx(800.0));
    CHECK(!rig.core.frame().has_value()); // nothing changed
    CHECK(rig.host.framesRunning);
    rig.host.time += 1.0; // still for a second
    CHECK(!rig.core.frame().has_value());
    CHECK(!rig.host.framesRunning);
    rig.core.perform(GeoActionViewTop); // lands at once, motion being reduced
    CHECK(rig.host.framesRunning);
    CHECK(rig.core.frame().has_value());
}

TEST_CASE("a snapshot draws the view offscreen through the backend") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    rig.open();
    const std::vector<u8> pixels = rig.core.snapshot();
    CHECK(rig.renderer.offscreenRenders == 1);
    CHECK(pixels.size() == usize(64) * 48 * 4);
}

TEST_CASE("the view cube and scale bar can be left out, of frames and snapshots") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    const std::optional<engine::Frame> shown = rig.core.frame();
    REQUIRE(shown.has_value());
    CHECK(shown->overlay.visible);
    rig.core.snapshot();
    CHECK(rig.renderer.offscreenOverlay);

    rig.core.setOverlayShown(false);
    const std::optional<engine::Frame> plain = rig.core.frame(); // leaving it out draws a frame
    REQUIRE(plain.has_value());
    CHECK(!plain->overlay.visible);
    rig.core.snapshot();
    CHECK(!rig.renderer.offscreenOverlay);

    rig.core.setOverlayShown(true);
    const std::optional<engine::Frame> again = rig.core.frame();
    REQUIRE(again.has_value());
    CHECK(again->overlay.visible);
}

TEST_CASE("the view moving reschedules refinement, which then draws in full") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    const usize before = rig.host.refinementDelays.size();
    rig.core.perform(GeoActionFit);
    CHECK(rig.host.refinementDelays.size() == before + 1);
    CHECK(rig.host.refinementDelays.back() == doctest::Approx(0.3));
    // A model without tolerances, as this rig is, has nothing to refine.
    rig.core.refinementDue();
    CHECK(rig.host.refinements.empty());
}

TEST_CASE("the shell is classified from views read back later, and stale ones are dropped") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.renderer.deferIds = true;
    rig.openTwoMeshes();
    rig.core.perform(GeoActionToggleSeeThrough);
    // Fourteen views are asked for at once, and nothing is decided until they are all back.
    CHECK(rig.renderer.pendingIds.size() == 14);
    rig.host.framesRunning = false;
    rig.renderer.deliverIds();
    // No part hides another, so no second round is needed, and the view is drawn again.
    CHECK(rig.renderer.pendingIds.empty());
    CHECK(rig.host.framesRunning);

    // With see-through on, a file added to the view is classified when it finishes importing.
    // Views of files closed since, still in flight, change nothing when they arrive.
    rig.openMesh(true);
    REQUIRE(rig.renderer.pendingIds.size() == 14);
    rig.core.close();
    rig.host.framesRunning = false;
    rig.renderer.deliverIds();
    CHECK(!rig.host.framesRunning);
}

namespace {

// The see-through and section the next frame draws with.
std::pair<float, u32> seeThroughAndCuts(Rig& rig) {
    rig.core.requestFrame();
    const std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    return {frame->view.uniforms.seeThrough, frame->view.uniforms.sectionPlaneCount};
}

GeoSection cutAcrossX() {
    GeoSection section{};
    section.enabled[0] = true;
    section.position[0] = 0.5f;
    return section;
}

} // namespace

TEST_CASE("see-through and section are a file's own: the next file opened starts without them") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openTwoMeshes();
    rig.core.perform(GeoActionToggleSeeThrough);
    rig.core.setSection(cutAcrossX());
    CHECK(seeThroughAndCuts(rig) == std::pair<float, u32>{1.0f, 1});
    const usize views = rig.renderer.pendingIds.size();
    // Another file in its place: no see-through, no cut, and nothing classified at its end.
    rig.openTwoMeshes();
    CHECK(seeThroughAndCuts(rig) == std::pair<float, u32>{0.0f, 0});
    CHECK(rig.renderer.pendingIds.size() == views);
    // Closing does the same.
    rig.core.perform(GeoActionToggleSeeThrough);
    rig.core.setSection(cutAcrossX());
    rig.core.close();
    rig.openTwoMeshes();
    CHECK(seeThroughAndCuts(rig) == std::pair<float, u32>{0.0f, 0});
}

TEST_CASE("a file added to the view keeps the see-through and section of what is open") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.renderer.deferIds = true;
    rig.openMesh();
    rig.core.perform(GeoActionToggleSeeThrough);
    rig.core.setSection(cutAcrossX());
    rig.renderer.deliverIds();
    // The added file is classified at its import's end, as the two touch.
    rig.openMesh(true);
    CHECK(rig.renderer.pendingIds.size() == 14);
    rig.renderer.deliverIds();
    CHECK(seeThroughAndCuts(rig) == std::pair<float, u32>{1.0f, 1});
}

TEST_CASE("the shell is classified at once by a renderer that can wait for the GPU") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openMesh();
    rig.host.framesRunning = false;
    rig.core.perform(GeoActionToggleSeeThrough);
    CHECK(rig.renderer.pendingIds.empty());
    CHECK(rig.host.framesRunning);
}

namespace {

// The reports of annotation layers the core has sent, parsed.
std::vector<json::Value> annotationReports(const FakeHost& host) {
    std::vector<json::Value> reports;
    for (usize e = 0; e < host.events.size(); ++e) {
        if (host.events[e] == GeoEventAnnotations) {
            json::Value report;
            std::string error;
            REQUIRE_MESSAGE(json::parse(host.messages[e], report, error), error);
            reports.push_back(std::move(report));
        }
    }
    return reports;
}

std::string rigLayer(std::string_view id, std::string_view model, std::string_view targets) {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "{}", "title": "T",
                          "model": {{"name": "{}"}}, "items": [{{"id": "a", "title": "A",
                          "emphasis": [{}]}}]}})",
                       id, model, targets);
}

} // namespace

TEST_CASE("a layer is refused when no model is open, and says why") {
    Rig rig;
    rig.core.setAnnotations(rigLayer("l", "rig.step", ""));
    const std::vector<json::Value> reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 1);
    CHECK(reports[0]["layer"].asString() == "l");
    CHECK(reports[0]["refused"].asString().find("No model") != std::string::npos);
    CHECK(rig.core.annotations().empty());
    rig.core.setAnnotations("{not json");
    CHECK(annotationReports(rig.host).back()["refused"].isString());
}

TEST_CASE("a layer resolves once its file has finished opening, and reports how") {
    Rig rig;
    rig.core.openFile("/models/rig.step", false);
    const u64 token = rig.host.imports.back().first;
    for (const auto& segment : rigSegments()) {
        rig.core.addSegment(token, segment);
    }
    // The rig keeps no source ids, so ids are unsupported; its nodes have no names, and a name
    // must have one character at least, so the first emphasis is skipped as it is read.
    rig.core.setAnnotations(rigLayer("l", "rig.step",
                                     R"({"target": {"names": [""]}, "tone": "note"},
                                        {"target": {"part": "#5"}, "tone": "caution"},
                                        {"target": {"names": ["nothing"]}, "tone": "note"})"));
    CHECK(annotationReports(rig.host).empty()); // not yet: the file is still opening
    CHECK(rig.core.annotations().size() == 1);
    engine::ImportResult result{true, false, "", "/cache/rig.geoblob"};
    result.sourceBytes = 1234;
    rig.core.importFinished(token, result);
    std::vector<json::Value> reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 1);
    const json::Value& report = reports[0];
    CHECK(report["layer"].asString() == "l");
    CHECK(report["file"].asNumber() == 0);
    CHECK_FALSE(report["stale"].asBool(true));
    CHECK(report["targets"]["ok"].asNumber() == 0);
    CHECK(report["targets"]["unsupported"].asNumber() == 1);
    CHECK(report["targets"]["missing"].asNumber() == 1);
    REQUIRE(report["problems"].size() == 2);
    CHECK(report["problems"][0]["status"].asString() == "unsupported");
    CHECK(report["problems"][1]["item"].asString() == "a");
    CHECK(report["problems"][1]["emphasis"].asNumber() == 2); // its place in the document
    CHECK(report["problems"][1]["step"].asNumber() == 0);
    REQUIRE(report["skipped"].size() == 1);
    CHECK(report["skipped"][0].asString().find("emphasis[0]") != std::string::npos);

    // Set again with the same id, now that the file is open, it replaces the first and reports at
    // once; made for another file, what does not resolve is stale.
    rig.core.setAnnotations(rigLayer("l", "other.step", R"({"target": {"names": ["x"]},
                                                           "tone": "note"})"));
    reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 2);
    CHECK(reports[1]["stale"].asBool());
    CHECK(reports[1]["targets"]["stale"].asNumber() == 1);
    CHECK(rig.core.annotations().size() == 1);

    rig.core.setAnnotations(rigLayer("m", "rig.step", ""));
    CHECK(rig.core.annotations().size() == 2);
    rig.core.clearAnnotations("l");
    CHECK(rig.core.annotations().size() == 1);
    rig.core.close();
    CHECK(rig.core.annotations().empty()); // layers go with the files they are on
}

#if defined(GEO_TEST_WORKER_PATH)

// The drive's tones (drive_fixture.h) are drawn over your state: looks and face bytes the renderer
// is given, never written into your own. Taken away, nothing of them stays.
TEST_CASE("a layer's tones reach the renderer over your state, and leave nothing behind") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
    rig.core.openFile("/models/drive.step", false);
    const u64 token = rig.host.imports.back().first;
    {
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        for (const auto& segment : segments) {
            rig.core.addSegment(token, segment);
        }
    }
    rig.core.importFinished(token, {true, false, "", blob});
    REQUIRE(rig.core.frame().has_value());
    const std::vector<u16> plainLooks = rig.renderer.looks;
    const usize plainTexels = rig.renderer.paletteTexels;
    REQUIRE(plainLooks.size() == 6);
    const auto toneBits = [&] {
        return std::count_if(rig.renderer.faceBytes.begin(), rig.renderer.faceBytes.end(),
                             [](u8 byte) { return (byte >> kFaceToneShift) != 0; });
    };
    CHECK(toneBits() == 0);

    rig.core.setAnnotations(test::driveTones());
    const json::Value report = annotationReports(rig.host).back();
    CHECK(report["targets"]["ok"].asNumber() == 7);
    REQUIRE(rig.core.frame().has_value());
    // The palette gains the tones' looks and the quiet one, after the scene's own.
    CHECK(rig.renderer.paletteTexels == plainTexels + 7 * 3);
    const u32 base = u32(plainTexels / 3);
    CHECK(rig.renderer.toneLooks == base);
    // Placed in order: the housing, quiet but for two faces, then a part in each tone.
    REQUIRE(rig.renderer.looks.size() == 6);
    CHECK(rig.renderer.looks[0] == base + 6);
    for (u32 o = 1; o < 6; ++o) {
        CHECK(rig.renderer.looks[o] == base + o - 1);
    }
    CHECK(toneBits() == 2);

    // Hidden while toned: the renderer has both; then the tones go, and your hide stays.
    rig.core.nodeAction(0, 6, GeoNodeHide); // gizmo, the last node
    REQUIRE(rig.core.frame().has_value());
    CHECK((rig.renderer.words[5].flags & kStateHidden) != 0);
    CHECK(toneBits() == 2);
    rig.core.clearAnnotations("tones");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.looks == plainLooks);
    CHECK(rig.renderer.paletteTexels == plainTexels);
    CHECK(toneBits() == 0);
    CHECK((rig.renderer.words[5].flags & kStateHidden) != 0);
    unlink(blob.c_str());
}

#endif
