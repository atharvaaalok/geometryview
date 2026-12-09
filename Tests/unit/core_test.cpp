// The engine core driven as a platform drives it, through a fake renderer and a fake host that
// record what they are asked. Runs natively and as WebAssembly, since the core is portable.
#include "base/json.h"
#include "cache/blob_writer.h"
#include "core/core.h"
#include "core/offscreen_view.h"
#include "format/mesh_request.h"
#include "import.h"
#include "kit/detail.h"
#include "render/colour_maps.h"
#include "scene/segment.h"

#include <bit>
#include <doctest/doctest.h>
#include <set>
#include <unistd.h>

#if defined(GEO_TEST_WORKER_PATH)
#include "drive_fixture.h"

#include <fcntl.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <numbers>
#include <random>
#include <string>
#include <vector>

using namespace geo;
using format::NodeKind;

namespace {

class FakeRenderer final : public render::Backend {
public:
    void syncScene(const scene::Scene& scene) override {
        ++sceneSyncs;
        sceneOccurrences = scene.occurrenceCount();
        annotationIds = 1;
        annotationBases.clear();
        for (u32 d = 0; d < scene.documentCount(); ++d) {
            if (!scene.document(d).annotation()) {
                annotationIds += scene.document(d).idCount();
            }
        }
        for (u32 d = 0; d < scene.documentCount(); ++d) {
            const scene::Document& document = scene.document(d);
            if (document.annotation() && document.hasModel()) {
                for (u32 o = 0; o < document.model().occurrences.size(); ++o) {
                    annotationBases.push_back(annotationIds + document.idBase(o));
                }
            }
        }
    }
    void syncState(const model::FaceState& state) override {
        words.assign(state.occurrenceWords().begin(), state.occurrenceWords().end());
        faceBytes.assign(state.faceBytes().begin(), state.faceBytes().end());
    }
    void setStyle(const StyleUniforms& style, bool) override { toneLooks = style.toneLooks; }
    void syncLooks(std::span<const u16> lookOf, std::span<const u32> palette) override {
        looks.assign(lookOf.begin(), lookOf.end());
        paletteTexels = palette.size();
        paletteWords.assign(palette.begin(), palette.end());
    }
    void setShellGroups(std::span<const u32>) override {}
    void syncMarks(std::span<const MarkSegment> segments) override {
        marks.assign(segments.begin(), segments.end());
        ++markSyncs;
    }
    void syncOutlines(std::span<const MarkSegment> segments) override {
        outlines.assign(segments.begin(), segments.end());
        ++outlineSyncs;
    }
    void syncLabels(std::span<const LabelGlyph> glyphs) override {
        labels.assign(glyphs.begin(), glyphs.end());
        ++labelSyncs;
    }
    void setReducedDetail(bool reduced) override { reducedDetail = reduced; }
    void setTriangleLines(bool shown) override { triangleLines = shown; }
    void queryTriangle(const TriangleQuery& query) override { triangleQueries.push_back(query); }
    std::optional<TriangleAnswer> triangleAnswer() const override { return answer; }
    void syncTriangleMarks(std::span<const TriangleMark> selected, bool hovered) override {
        triangleMarks.assign(selected.begin(), selected.end());
        triangleHovered = hovered;
    }
    u64 sceneTriangles() const override { return 0; }
    u64 sceneEdgeSegments() const override { return 0; }
    void resize(u32 w, u32 h) override {
        width = w;
        height = h;
    }
    float glyphAdvance() const override { return 16.0f; }
    std::optional<render::PixelHit> readPixel(int, int,
                                              const render::DepthDecoder&) const override {
        return pixel;
    }
    bool canRead(int, int, u64 since) const override { return readable && since <= drawn; }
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
    std::vector<u8> renderOffscreen(const render::ViewState&, const render::Overlay* overlay,
                                    const render::DetailFrame*) override {
        ++offscreenRenders;
        offscreenOverlay = overlay != nullptr && overlay->visible;
        return std::vector<u8>(usize(width) * height * 4);
    }

    // What the renderer was last given to draw.
    std::vector<OccurrenceState> words;
    std::vector<u8> faceBytes;
    std::vector<u16> looks;
    usize paletteTexels = 0;
    std::vector<u32> paletteWords;
    u32 toneLooks = 0;
    std::vector<MarkSegment> marks;
    u32 markSyncs = 0;
    std::vector<MarkSegment> outlines;
    u32 outlineSyncs = 0;
    std::vector<LabelGlyph> labels;
    u32 labelSyncs = 0;
    std::optional<render::PixelHit> pixel; // what every pixel shows
    bool readable = true;                  // whether pixel answers from a frame drawn
    u64 drawn = UINT64_MAX;                // the newest frame it answers from (ViewState::serial)
    u32 sceneSyncs = 0, offscreenRenders = 0, width = 0, height = 0;
    u32 sceneOccurrences = 0; // in the scene last synced, annotation meshes and all
    u32 annotationIds = 0;    // where the annotation meshes' pick ids start in it
    std::vector<u32> annotationBases; // each annotation mesh occurrence's first pick id
    bool reducedDetail = false;
    bool triangleLines = false;
    std::vector<TriangleQuery> triangleQueries;
    std::optional<TriangleAnswer> answer;
    std::vector<TriangleMark> triangleMarks;
    bool triangleHovered = false;
    bool offscreenOverlay = false; // whether the last offscreen render had a visible overlay
};

// A part made quiet: the quiet look, or its quiet twin with a trace of its own colour (0.15),
// both after the tones' looks.
[[maybe_unused]] bool quiet(const FakeRenderer& renderer, u32 o) {
    return (renderer.looks[o] & kLookIndex) >= renderer.toneLooks + u32(render::kToneCount);
}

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
    bool packsMeshes() const override { return packs; }
    void packMeshes(u64 token, std::vector<u8> request) override {
        meshes.push_back({token, std::move(request)});
    }
    void cancelRefinement() override {}
    void evictCache(std::vector<std::string> keep) override { evictions.push_back(keep); }
    bool readFaces(u64 read, const std::string& path, std::vector<u32> definitions) override {
        faceReads.push_back({read, path, std::move(definitions)});
        return canReadFaces;
    }
    bool readBytes(u64 read, const std::string& path, bool source, u64 offset,
                   u32 length) override {
        byteReads.push_back({read, path, source, offset, length});
        return true;
    }
    void emit(const GeoEvent& event) override {
        events.push_back(event.kind);
        messages.push_back(event.message);
        nodes.push_back(event.node);
        dones.push_back(event.done);
        totals.push_back(event.total);
        if (event.kind == GeoEventAnswer) {
            answers.push_back({event.done, GeoQuestion(event.total), event.message});
        }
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
    void publishDetail(const gallery::Display* detail, float height,
                       std::string_view facts) override {
        ++detailPublishes;
        detailFacts = facts;
        detailShown = detail != nullptr;
        detailHeight = height;
        detailTexts.clear();
        detailItems = detail != nullptr ? detail->items() : std::vector<GeoGalleryItem>{};
        for (const GeoGalleryItem& item :
             detail != nullptr ? detail->items() : std::vector<GeoGalleryItem>{}) {
            if (item.kind == GeoItemText) {
                detailTexts.push_back(detail->textBuffer().substr(item.text, item.text_length));
            }
        }
    }

    void publishPrograms(const gallery::Display* programs, float height) override {
        ++programsPublishes;
        programsHeight = programs != nullptr ? height : 0.0f;
        programsItems = programs != nullptr ? programs->items() : std::vector<GeoGalleryItem>{};
    }

    bool saw(GeoEventKind kind) const {
        return std::find(events.begin(), events.end(), kind) != events.end();
    }
    // The message of the newest event of a kind.
    std::string last(GeoEventKind kind) const {
        for (usize i = events.size(); i-- > 0;) {
            if (events[i] == kind) {
                return messages[i];
            }
        }
        return {};
    }

    u32 programsPublishes = 0;
    float programsHeight = 0.0f;
    std::vector<GeoGalleryItem> programsItems;

    double time = 100.0;
    bool framesRunning = false;
    std::vector<double> refinementDelays;
    std::vector<std::pair<u64, std::string>> imports;
    bool packs = true;
    std::vector<std::pair<u64, std::vector<u8>>> meshes; // every pack asked for
    std::vector<std::pair<u64, u32>> refinements;
    std::vector<u64> cancelled;
    std::vector<std::vector<std::string>> evictions;
    struct FaceRead {
        u64 read;
        std::string path;
        std::vector<u32> definitions;
    };
    std::vector<FaceRead> faceReads; // every ask, read or not
    bool canReadFaces = false;
    struct ByteRead {
        u64 read;
        std::string path;
        bool source;
        u64 offset;
        u32 length;
    };
    std::vector<ByteRead> byteReads;
    std::vector<GeoEventKind> events;
    std::vector<std::string> messages;
    std::vector<u32> nodes;
    std::vector<u32> dones;
    std::vector<u32> totals;
    struct Answer {
        u32 ask;
        GeoQuestion question;
        std::string json;
    };
    std::vector<Answer> answers;
    std::vector<std::shared_ptr<scene::Segment>> models;
    std::vector<std::vector<model::NodeVisibility>> nodeStates;
    engine::Summary summary;
    u32 swatchCount = 0;
    u32 detailPublishes = 0;
    bool detailShown = false;
    float detailHeight = 0.0f;
    std::vector<std::string> detailTexts;
    std::vector<GeoGalleryItem> detailItems;
    std::string detailFacts;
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
    CHECK(rig.core.layerCount() == 0);
    rig.core.setAnnotations("{not json");
    CHECK(annotationReports(rig.host).back()["refused"].isString());
}

TEST_CASE("an STL's only node, which has no name or ids, is named as the root") {
    Rig rig;
    rig.openMesh();
    rig.core.setAnnotations(
        rigLayer("l", "mesh.stl", R"({"target": {"names": []}, "tone": "critical"},
                                                         {"target": {"names": [""]}, "tone": "note"})"));
    const std::vector<json::Value> reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 1);
    CHECK(reports[0]["targets"]["ok"].asNumber() == 2);
    CHECK(reports[0]["problems"].size() == 0);
    CHECK(reports[0]["skipped"].size() == 0);
}

TEST_CASE("a layer resolves once its file has finished opening, and reports how") {
    Rig rig;
    rig.core.openFile("/models/rig.step", false);
    const u64 token = rig.host.imports.back().first;
    for (const auto& segment : rigSegments()) {
        rig.core.addSegment(token, segment);
    }
    // The rig keeps no source ids, so ids are unsupported; its root has no name, which "" names.
    rig.core.setAnnotations(rigLayer("l", "rig.step",
                                     R"({"target": {"names": [""]}, "tone": "note"},
                                        {"target": {"part": "#5"}, "tone": "caution"},
                                        {"target": {"names": ["nothing"]}, "tone": "note"})"));
    CHECK(annotationReports(rig.host).empty()); // not yet: the file is still opening
    CHECK(rig.core.layerCount() == 1);
    engine::ImportResult result{true, false, "", "/cache/rig.geoblob"};
    result.sourceBytes = 1234;
    rig.core.importFinished(token, result);
    std::vector<json::Value> reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 1);
    const json::Value& report = reports[0];
    CHECK(report["layer"].asString() == "l");
    CHECK(report["file"].asNumber() == 0);
    CHECK_FALSE(report["stale"].asBool(true));
    CHECK(report["targets"]["ok"].asNumber() == 1);
    CHECK(report["targets"]["unsupported"].asNumber() == 1);
    CHECK(report["targets"]["missing"].asNumber() == 1);
    REQUIRE(report["problems"].size() == 2);
    CHECK(report["problems"][0]["status"].asString() == "unsupported");
    CHECK(report["problems"][1]["item"].asString() == "a");
    CHECK(report["problems"][1]["emphasis"].asNumber() == 2); // its place in the document
    CHECK(report["problems"][1]["step"].asNumber() == 0);
    CHECK(report["skipped"].size() == 0);

    // Set again with the same id, now that the file is open, it replaces the first and reports at
    // once; made for another file, what does not resolve is stale.
    rig.core.setAnnotations(rigLayer("l", "other.step", R"({"target": {"names": ["x"]},
                                                           "tone": "note"})"));
    reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 2);
    CHECK(reports[1]["stale"].asBool());
    CHECK(reports[1]["targets"]["stale"].asNumber() == 1);
    CHECK(rig.core.layerCount() == 1);

    rig.core.setAnnotations(rigLayer("m", "rig.step", ""));
    CHECK(rig.core.layerCount() == 2);
    rig.core.clearAnnotations("l");
    CHECK(rig.core.layerCount() == 1);
    rig.core.close();
    CHECK(rig.core.layerCount() == 0); // layers go with the files they are on
}

namespace {

// Packs a mesh request as the host's importer does, and hands its segments to the core for `token`.
void packFor(Rig& rig, u64 token, std::span<const u8> request) {
    char path[] = "/tmp/geocorepackXXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    import::ImportResult result;
    std::string error;
    REQUIRE_MESSAGE(import::importMesh(request, fd, nullptr, result, error), error);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
    close(fd);
    unlink(path);
    for (const std::shared_ptr<scene::Segment>& segment : segments) {
        rig.core.addSegment(token, segment);
    }
    rig.core.importFinished(token, {true, false, "", ""});
}

std::string meshLayer(std::string_view id, double x) {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "{}", "title": "M",
        "items": [
          {{"id": "blob", "title": "Blob", "tone": "critical", "shapes": [{{"kind": "mesh",
            "positions": [{}, 0, 0, {}, 0, 0, {}, 1, 0, {}, 0, 1],
            "triangles": [0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3]}}]}},
          {{"id": "spot", "title": "Spot", "shapes": [{{"kind": "point", "at": [0, 0, 0]}}]}}]}})",
                       id, x, x + 1.0, x, x);
}

} // namespace

TEST_CASE("meshes are packed by the host and drawn after the files, but are none of them") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    rig.openMesh();
    REQUIRE(rig.core.frame().has_value());
    const std::optional<Aabb> bounds = rig.core.sceneBounds();
    const u32 syncs = rig.renderer.sceneSyncs;
    CHECK(rig.renderer.sceneOccurrences == 1);

    // A layer without meshes asks for no pack.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "lines",
        "title": "L", "items": [{"id": "p", "title": "P",
          "shapes": [{"kind": "point", "at": [0, 0, 0]}]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.host.meshes.empty());
    CHECK(rig.renderer.words.size() == 1);

    // One with a mesh asks once; until it is packed, nothing more is drawn.
    rig.core.setAnnotations(meshLayer("m", 5.0));
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.host.meshes.size() == 1);
    CHECK(rig.renderer.sceneSyncs == syncs);
    const auto [token, request] = rig.host.meshes[0];
    packFor(rig, token, request);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneSyncs == syncs + 1);
    CHECK(rig.renderer.sceneOccurrences == 2);
    // The renderer's state and looks reach the mesh, in its tone's look.
    REQUIRE(rig.renderer.words.size() == 2);
    CHECK(rig.renderer.words[1].flags == 0);
    REQUIRE(rig.renderer.looks.size() == 2);
    CHECK(rig.renderer.looks[1] == rig.renderer.toneLooks + u32(annotate::Tone::Critical));
    CHECK(rig.renderer.looks[0] < rig.renderer.toneLooks); // the file keeps its own look
    // But no tree, no framing, no facts: the files are as they were.
    CHECK(rig.host.models.size() == 1);
    CHECK(rig.core.sceneBounds()->max.x == bounds->max.x);
    CHECK(rig.host.summary.hiddenOccurrences == 0);

    // A click on it focuses its item, and selects nothing; again leaves.
    const auto focusSaid = [&] {
        std::vector<std::string> said;
        for (usize e = 0; e < rig.host.events.size(); ++e) {
            if (rig.host.events[e] == GeoEventFocusChanged) {
                said.push_back(rig.host.messages[e]);
            }
        }
        return said;
    };
    const auto click = [&](double at) {
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, 20, 20, 0, 0, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, 20, 20, 0, 0, at + 0.05});
    };
    const auto selections = [&] {
        return std::count(rig.host.events.begin(), rig.host.events.end(), GeoEventSelectionChanged);
    };
    const auto selected = selections();
    rig.renderer.pixel = render::PixelHit{rig.renderer.annotationIds, 10.0};
    click(10.0);
    REQUIRE_FALSE(focusSaid().empty());
    CHECK(focusSaid().back() == R"({"layer": "m", "item": "blob"})");
    click(11.0);
    CHECK(focusSaid().back().empty());
    CHECK(selections() == selected);
    rig.renderer.pixel.reset();

    // Another item focused: in glass the mesh is ghosted, quiet it takes the quiet look.
    rig.core.focus("m", "spot");
    rig.core.setFocusContext(GeoFocusGlass);
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.renderer.words.size() == 2);
    CHECK((rig.renderer.words[1].flags & kStateGhost) != 0);
    rig.core.setFocusContext(GeoFocusQuiet);
    REQUIRE(rig.core.frame().has_value());
    CHECK((rig.renderer.words[1].flags & kStateGhost) == 0);
    CHECK(rig.renderer.looks[1] == rig.renderer.toneLooks + annotate::kToneCount);
    rig.core.focus("m", "");

    // Sent again unchanged, nothing is packed again; with other meshes, the pack in flight goes.
    rig.core.setAnnotations(meshLayer("m", 5.0));
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.host.meshes.size() == 1);
    CHECK(rig.renderer.sceneOccurrences == 2);
    const u32 drawnSyncs = rig.renderer.sceneSyncs;
    rig.core.setAnnotations(meshLayer("m", 9.0));
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.host.meshes.size() == 2);
    // The old meshes stay drawn, as they were, until the new are packed: no frame of neither.
    CHECK(rig.renderer.sceneOccurrences == 2);
    CHECK(rig.renderer.sceneSyncs == drawnSyncs);
    CHECK(rig.renderer.looks[1] == rig.renderer.toneLooks + u32(annotate::Tone::Critical));
    rig.core.setAnnotations(meshLayer("m", 12.0));
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.host.meshes.size() == 3);
    CHECK(std::find(rig.host.cancelled.begin(), rig.host.cancelled.end(),
                    rig.host.meshes[1].first) != rig.host.cancelled.end());
    // A late result for the pack given up is ignored: nothing to draw again.
    packFor(rig, rig.host.meshes[1].first, rig.host.meshes[1].second);
    CHECK_FALSE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneSyncs == drawnSyncs);
    packFor(rig, rig.host.meshes[2].first, rig.host.meshes[2].second);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneOccurrences == 2);
    CHECK(rig.renderer.sceneSyncs == drawnSyncs + 1);

    // Taken away, the meshes go, and the renderer is given your own state again.
    rig.core.clearAnnotations("m");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneOccurrences == 1);
    CHECK(rig.renderer.words.size() == 1);
    CHECK(rig.renderer.looks.size() == 1);
}

TEST_CASE("a host that can't pack meshes is never asked, and the report says why") {
    FakeRenderer renderer;
    FakeHost host;
    host.packs = false;
    engine::Core core(renderer, host);
    core.openFile("/models/mesh.stl", false);
    const u64 token = host.imports.back().first;
    for (const auto& segment : meshSegments()) {
        core.addSegment(token, segment);
    }
    core.importFinished(token, {true, false, "", "/cache/mesh.geoblob"});
    core.setAnnotations(meshLayer("m", 5.0));
    REQUIRE(core.frame().has_value());
    CHECK(host.meshes.empty());
    const auto said = std::find(host.events.begin(), host.events.end(), GeoEventAnnotations);
    REQUIRE(said != host.events.end());
    const std::string& report = host.messages[usize(said - host.events.begin())];
    CAPTURE(report);
    CHECK(report.find(R"("unsupported":1)") != std::string::npos);
    CHECK(report.find(R"({"item":"blob","shape":0,"status":"unsupported"})") != std::string::npos);
}

#if defined(GEO_TEST_WORKER_PATH)

// The drive's tones (drive_fixture.h) are drawn over your state: looks and face bytes the renderer
// is given, never written into your own. Taken away, nothing of them stays.
// Opens the drive in the rig, as a platform would; returns its cache file, for the test to remove.
// Opens the cache file `blob` as a platform would, as `path`.
void openBlob(Rig& rig, const std::string& blob, const char* path) {
    rig.core.resize(64, 48, 1.0f);
    rig.core.openFile(path, false);
    const u64 token = rig.host.imports.back().first;
    const int fd = open(blob.c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    std::string error;
    REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
    close(fd);
    for (const auto& segment : segments) {
        rig.core.addSegment(token, segment);
    }
    rig.core.importFinished(token, {true, false, "", blob});
    REQUIRE(rig.core.frame().has_value());
}

std::string openDrive(Rig& rig) {
    rig.core.resize(64, 48, 1.0f);
    const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
    rig.core.openFile("/models/drive.step", false);
    const u64 token = rig.host.imports.back().first;
    const int fd = open(blob.c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<std::shared_ptr<scene::Segment>> segments;
    std::string error;
    REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
    close(fd);
    for (const auto& segment : segments) {
        rig.core.addSegment(token, segment);
    }
    rig.core.importFinished(token, {true, false, "", blob});
    REQUIRE(rig.core.frame().has_value());
    return blob;
}

// Keeps nothing of what it places, as the page's renderer keeps geometry only on the GPU.
struct GpuOnly final : scene::SegmentSink {
    std::shared_ptr<scene::Placement> place(u64) override {
        return std::make_shared<scene::Placement>();
    }
    void write(scene::Placement&, u64, std::span<const u8>) override {}
};

std::vector<u8> fileBytes(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY);
    REQUIRE(fd >= 0);
    std::vector<u8> bytes(usize(lseek(fd, 0, SEEK_END)));
    REQUIRE(pread(fd, bytes.data(), bytes.size(), 0) == ssize_t(bytes.size()));
    close(fd);
    return bytes;
}

// Opens the drive as the page does: its cache file streamed, its geometry placed on the GPU, so
// memory keeps no face records. Returns the cache file's path.
std::string streamDrive(Rig& rig) {
    rig.core.resize(64, 48, 1.0f);
    const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
    rig.core.openFile("/models/drive.step", false);
    const u64 token = rig.host.imports.back().first;
    GpuOnly gpu;
    scene::CacheStream stream(&gpu, [&](std::shared_ptr<scene::Segment> segment) {
        rig.core.addSegment(token, segment);
    });
    std::string error;
    REQUIRE_MESSAGE(stream.append(fileBytes(blob), error), error);
    REQUIRE_MESSAGE(stream.finish(error), error);
    engine::ImportResult result{true, true, "", ""};
    result.sourceHash = stream.sourceHash();
    rig.core.importFinished(token, result);
    REQUIRE(rig.core.frame().has_value());
    return blob;
}

// What a host reads again of `blob` for `definitions`, as the page's does.
annotate::ReadFaces readFacesOf(const std::string& blob, const std::vector<u32>& definitions) {
    annotate::ReadFaces faces{definitions,
                              std::vector<std::vector<format::FaceRecord>>(definitions.size())};
    scene::CacheStream stream(nullptr, [&](std::shared_ptr<scene::Segment> segment) {
        const format::SegmentView& view = segment->view();
        for (const format::DefinitionRecord& record : view.definitions) {
            const auto at =
                std::lower_bound(definitions.begin(), definitions.end(), record.definition);
            if (at != definitions.end() && *at == record.definition) {
                const auto first = view.faces.begin() + record.firstFace;
                faces.faces[usize(at - definitions.begin())].assign(first,
                                                                    first + record.faceCount);
            }
        }
    });
    std::string error;
    REQUIRE_MESSAGE(stream.append(fileBytes(blob), error), error);
    REQUIRE_MESSAGE(stream.finish(error), error);
    return faces;
}

TEST_CASE("faces the geometry keeps only on the GPU are read again, and the layer reports then") {
    Rig rig;
    rig.host.canReadFaces = true;
    const std::string blob = streamDrive(rig);
    const auto toneBits = [&] {
        return std::count_if(rig.renderer.faceBytes.begin(), rig.renderer.faceBytes.end(),
                             [](u8 byte) { return (byte >> kFaceToneShift) != 0; });
    };

    // The parts tone at once; the report waits for the faces, asked for once, of the housing.
    rig.core.setAnnotations(test::driveTones());
    CHECK(annotationReports(rig.host).empty());
    REQUIRE(rig.host.faceReads.size() == 1);
    const FakeHost::FaceRead asked = rig.host.faceReads[0];
    CHECK(asked.path == "/models/drive.step");
    CHECK(asked.definitions.size() == 1);
    REQUIRE(rig.core.frame().has_value());
    CHECK(toneBits() == 0);

    rig.core.facesRead(asked.read, std::nullopt, readFacesOf(blob, asked.definitions));
    std::vector<json::Value> reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 1);
    CHECK(reports[0]["targets"]["ok"].asNumber() == 7);
    CHECK(reports[0]["unreadFaces"].isNull());
    REQUIRE(rig.core.frame().has_value());
    CHECK(toneBits() == 2);
    // Read once: nothing more is asked, and a late answer changes nothing.
    rig.core.facesRead(asked.read, std::nullopt, readFacesOf(blob, asked.definitions));
    CHECK(rig.host.faceReads.size() == 1);
    CHECK(annotationReports(rig.host).size() == 1);

    // Sent again, the layer finds the faces it read already.
    rig.core.setAnnotations(test::driveTones());
    CHECK(rig.host.faceReads.size() == 1);
    reports = annotationReports(rig.host);
    REQUIRE(reports.size() == 2);
    CHECK(reports[1]["targets"]["ok"].asNumber() == 7);
    unlink(blob.c_str());
}

TEST_CASE("faces that can't be read again are reported unread, never guessed") {
    SUBCASE("no host reads them") {
        Rig rig;
        const std::string blob = streamDrive(rig);
        rig.core.setAnnotations(test::driveTones());
        CHECK(rig.host.faceReads.size() == 1);
        const std::vector<json::Value> reports = annotationReports(rig.host);
        REQUIRE(reports.size() == 1);
        CHECK(reports[0]["unreadFaces"].asNumber() == 2);
        unlink(blob.c_str());
    }
    SUBCASE("the file read is another version") {
        Rig rig;
        rig.host.canReadFaces = true;
        const std::string blob = streamDrive(rig);
        rig.core.setAnnotations(test::driveTones());
        REQUIRE(rig.host.faceReads.size() == 1);
        const FakeHost::FaceRead asked = rig.host.faceReads[0];
        std::array<u8, 16> other{};
        other.fill(7);
        rig.core.facesRead(asked.read, other, readFacesOf(blob, asked.definitions));
        const std::vector<json::Value> reports = annotationReports(rig.host);
        REQUIRE(reports.size() == 1);
        CHECK(reports[0]["unreadFaces"].asNumber() == 2);
        CHECK(rig.host.faceReads.size() == 1); // and not asked again
        unlink(blob.c_str());
    }
    SUBCASE("the read finds nothing") {
        Rig rig;
        rig.host.canReadFaces = true;
        const std::string blob = streamDrive(rig);
        rig.core.setAnnotations(test::driveTones());
        rig.core.facesRead(rig.host.faceReads[0].read, std::nullopt, {});
        const std::vector<json::Value> reports = annotationReports(rig.host);
        REQUIRE(reports.size() == 1);
        CHECK(reports[0]["unreadFaces"].asNumber() == 2);
        unlink(blob.c_str());
    }
    SUBCASE("the layer is replaced while it waits") {
        Rig rig;
        rig.host.canReadFaces = true;
        const std::string blob = streamDrive(rig);
        rig.core.setAnnotations(test::driveTones());
        rig.core.setAnnotations(test::driveTones());
        REQUIRE(rig.host.faceReads.size() == 2);
        const annotate::ReadFaces faces = readFacesOf(blob, rig.host.faceReads[0].definitions);
        rig.core.facesRead(rig.host.faceReads[0].read, std::nullopt, faces);
        CHECK(annotationReports(rig.host).empty()); // the layer that waited on it is gone
        rig.core.facesRead(rig.host.faceReads[1].read, std::nullopt, faces);
        CHECK(annotationReports(rig.host).size() == 1);
        // Another layer finds the housing's faces read already.
        rig.core.setAnnotations(test::driveFocus());
        CHECK(rig.host.faceReads.size() == 2);
        CHECK(annotationReports(rig.host).size() == 2);
        unlink(blob.c_str());
    }
    SUBCASE("everything closes while it waits") {
        Rig rig;
        rig.host.canReadFaces = true;
        const std::string blob = streamDrive(rig);
        rig.core.setAnnotations(test::driveTones());
        REQUIRE(rig.host.faceReads.size() == 1);
        const FakeHost::FaceRead asked = rig.host.faceReads[0];
        rig.core.close();
        rig.core.facesRead(asked.read, std::nullopt, readFacesOf(blob, asked.definitions));
        CHECK(annotationReports(rig.host).empty());
        unlink(blob.c_str());
    }
}

TEST_CASE("a layer's tones reach the renderer over your state, and leave nothing behind") {
    Rig rig;
    const std::string blob = openDrive(rig);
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
    CHECK(rig.host.faceReads.empty()); // mapped, its face records are in memory
    REQUIRE(rig.core.frame().has_value());
    // The palette gains the tones' looks and the quiet one, after the scene's own, then the
    // housing's quiet twin, the quiet look with a trace of its own colour (0.15).
    CHECK(rig.renderer.paletteTexels == plainTexels + 8 * 3);
    const u32 base = u32(plainTexels / 3);
    CHECK(rig.renderer.toneLooks == base);
    // Placed in order: the housing, quiet but for two faces, then a part in each tone.
    REQUIRE(rig.renderer.looks.size() == 6);
    CHECK(rig.renderer.looks[0] == base + 7);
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

// A layer to focus: the winding, seen from +x and cut at z = 0; the gizmo; the housing's front.
std::string driveFocusLayer(bool reveal = true) {
    return std::format(R"({{"schema": "geometryview.annotations/1", "id": "focus", "title": "F",
        "items": [
          {{"id": "winding", "title": "W", "reveal": {},
            "emphasis": [{{"target": {{"names": ["drive", "winding"]}}, "tone": "caution"}}],
            "view": {{"from": [1, 0, 0],
                      "section": [{{"point": [0, 0, 0], "normal": [0, 0, 1]}}]}}}},
          {{"id": "gizmo", "title": "G",
            "emphasis": [{{"target": {{"names": ["drive", "gizmo"]}}, "tone": "partner"}}]}},
          {{"id": "front", "title": "H",
            "emphasis": [{{"target": {{"names": ["drive", "housing"], "faces": ["{}"]}},
                          "tone": "critical"}}]}}]}})",
                       reveal, test::housingFaces()[2]);
}

// What each focus event said, in order: {"layer": ..., "item": ...}, or empty for leaving.
std::vector<std::string> focusEvents(const FakeHost& host) {
    std::vector<std::string> said;
    for (usize e = 0; e < host.events.size(); ++e) {
        if (host.events[e] == GeoEventFocusChanged) {
            said.push_back(host.messages[e]);
        }
    }
    return said;
}

std::string focusOn(const char* item) {
    return std::format(R"({{"layer": "focus", "item": "{}"}})", item);
}

// The tree node called `name` in the first file open.
u32 nodeNamed(const Rig& rig, std::string_view name) {
    const format::SegmentView& model = rig.host.models.at(0)->view();
    for (u32 n = 0; n < model.nodes.size(); ++n) {
        const format::NodeRecord& node = model.nodes[n];
        if (std::string_view(model.strings.data() + node.nameOffset, node.nameLength) == name) {
            return n;
        }
    }
    FAIL("no node ", name);
    return 0;
}

TEST_CASE("a focused item is framed from its side, cut, and shown over the rest in a context") {
    Rig rig;
    const std::string blob = openDrive(rig);
    rig.core.requestFrame();
    const std::optional<engine::Frame> first = rig.core.frame();
    REQUIRE(first.has_value());
    const simd_float3 forwardBefore = first->view.uniforms.forward;
    rig.core.setAnnotations(driveFocusLayer());
    CHECK(annotationReports(rig.host).back()["targets"]["ok"].asNumber() == 3);
    REQUIRE(rig.core.frame().has_value());
    const u32 base = rig.renderer.toneLooks;
    CHECK(rig.renderer.looks[5] == base + 4); // the gizmo, a partner while nothing is focused

    rig.core.focus("focus", "winding");
    CHECK(focusEvents(rig.host) == std::vector<std::string>{focusOn("winding")});
    std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    // Only what it names is toned: the gizmo goes quiet with the rest.
    for (u32 o = 0; o < 6; ++o) {
        CHECK((o == 2 ? rig.renderer.looks[o] == base + 1 : quiet(rig.renderer, o)));
    }
    // Its section, removing what is above z = 0; seen from +x.
    REQUIRE(frame->view.uniforms.sectionPlaneCount == 1);
    CHECK(frame->view.uniforms.sectionPlanes[0].z == doctest::Approx(1.0));
    CHECK(frame->view.uniforms.sectionPlanes[0].w == doctest::Approx(0.0));
    CHECK(frame->view.uniforms.forward.x == doctest::Approx(-1.0).epsilon(1e-4));

    // The rest as glass, or hidden; quiet again.
    rig.core.setFocusContext(GeoFocusGlass);
    REQUIRE(rig.core.frame().has_value());
    for (u32 o = 0; o < 6; ++o) {
        CHECK(((rig.renderer.words[o].flags & kStateGhost) != 0) == (o != 2));
    }
    rig.core.setFocusContext(GeoFocusHidden);
    REQUIRE(rig.core.frame().has_value());
    for (u32 o = 0; o < 6; ++o) {
        CHECK(((rig.renderer.words[o].flags & kStateHidden) != 0) == (o != 2));
        CHECK((rig.renderer.words[o].flags & kStateGhost) == 0);
    }
    rig.core.setFocusContext(GeoFocusQuiet);
    REQUIRE(rig.core.frame().has_value());
    for (u32 o = 0; o < 6; ++o) {
        CHECK((rig.renderer.words[o].flags & (kStateHidden | kStateGhost)) == 0);
    }

    // Hidden by you, it shows while focused, and is hidden again after.
    rig.core.nodeAction(0, nodeNamed(rig, "winding"), GeoNodeHide);
    REQUIRE(rig.core.frame().has_value());
    CHECK((rig.renderer.words[2].flags & kStateHidden) == 0);
    rig.core.perform(GeoActionLeaveFocus);
    CHECK(focusEvents(rig.host).back().empty());
    frame = rig.core.frame();
    REQUIRE(frame.has_value());
    CHECK((rig.renderer.words[2].flags & kStateHidden) != 0);
    CHECK(rig.renderer.looks[5] == base + 4);
    CHECK(frame->view.uniforms.sectionPlaneCount == 0);
    CHECK(simd_distance(frame->view.uniforms.forward, forwardBefore) < 1e-4f);

    // A face named: its part is kept from the context, and only the face is toned.
    rig.core.perform(GeoActionUndo);
    rig.core.setFocusContext(GeoFocusGlass);
    rig.core.focus("focus", "front");
    REQUIRE(rig.core.frame().has_value());
    for (u32 o = 0; o < 6; ++o) {
        CHECK(quiet(rig.renderer, o));
        CHECK(((rig.renderer.words[o].flags & kStateGhost) != 0) == (o != 0));
    }
    CHECK(std::count_if(rig.renderer.faceBytes.begin(), rig.renderer.faceBytes.end(),
                        [](u8 byte) { return (byte >> kFaceToneShift) != 0; }) == 1);
    unlink(blob.c_str());
}

TEST_CASE("an item that doesn't reveal leaves what you hid hidden, in every context") {
    Rig rig;
    const std::string blob = openDrive(rig);
    rig.core.setAnnotations(driveFocusLayer(false));
    rig.core.nodeAction(0, nodeNamed(rig, "winding"), GeoNodeHide);
    rig.core.focus("focus", "winding");
    for (const GeoFocusContext context : {GeoFocusQuiet, GeoFocusGlass, GeoFocusHidden}) {
        CAPTURE(int(context));
        rig.core.setFocusContext(context);
        REQUIRE(rig.core.frame().has_value());
        CHECK((rig.renderer.words[2].flags & kStateHidden) != 0);
        CHECK((rig.renderer.words[2].flags & kStateGhost) == 0);
    }
    // Sent again revealing, the same focus shows it.
    rig.core.setAnnotations(driveFocusLayer(true));
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.core.focused().has_value());
    CHECK((rig.renderer.words[2].flags & kStateHidden) == 0);
    unlink(blob.c_str());
}

TEST_CASE("a session's views, focus and hover: the kit's first, theirs to clear") {
    Rig rig;
    openDrive(rig);
    rig.core.resize(1600, 1200, 2.0f);
    REQUIRE(rig.core.frame().has_value());
    const auto shown = [&]() -> std::optional<float> {
        std::optional<engine::Frame> frame = rig.core.frame();
        REQUIRE(frame.has_value());
        return frame->detail ? std::optional(frame->detail->view.uniforms.halfHeight)
                             : std::nullopt;
    };

    // A close view of its own; another's, set later, shows in its place until cleared.
    rig.core.present("c1", "views.set",
                     R"({"id": "a", "at": [0, 0, 0], "size": 0.002, "letter": "A"})");
    CHECK(shown() == doctest::Approx(0.001f));
    rig.core.present("c2", "views.set", R"({"id": "b", "at": [0, 0, 0], "size": 0.004})");
    CHECK(shown() == doctest::Approx(0.002f));
    rig.core.present("c2", "views.clear", "{}");
    CHECK(shown() == doctest::Approx(0.001f));
    // What isn't a view is let be: nothing is drawn again.
    rig.core.present("c1", "views.set", R"({"id": "c", "at": [0, 0], "size": 1})");
    rig.core.present("c1", "views.set", R"({"id": "c", "at": [0, 0, 0], "size": -1})");
    rig.core.present("c1", "views.set",
                     R"({"id": "c", "at": [0, 0, 0], "size": 1, "letter": "ABCD"})");
    rig.core.present("c1", "views.sett", "{}");
    CHECK(!rig.core.frame().has_value());
    // The kit's focused item's view comes first, and the session's again once it is left.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "focus",
        "title": "F", "items": [{"id": "winding", "title": "W",
          "emphasis": [{"target": {"names": ["drive", "winding"]}, "tone": "caution"}],
          "view": {"detail": {"at": [0, 0, 0], "size": 0.0006, "letter": "C"}}}]})");
    rig.core.focus("focus", "winding");
    rig.core.settleCamera();
    CHECK(shown() == doctest::Approx(0.0003f));
    rig.core.focus("focus", "");
    rig.core.settleCamera();
    CHECK(shown() == doctest::Approx(0.001f));
    rig.core.present("c1", "clear", "");
    CHECK(!shown());

    // One of its drawn items focused: it, and only it, stands out, the drawings' others stepping
    // back too.
    rig.core.setDrawing("c1", 1, R"({"id": "d", "items": [
        {"kind": "line", "points": [[0, 0, 0], [10, 0, 0]]},
        {"kind": "line", "points": [[0, 0, 0], [0, 10, 0]]}]})");
    REQUIRE(rig.core.frame().has_value());
    u32 second = 0;
    for (const MarkSegment& s : rig.renderer.marks) {
        if ((s.flags & kMarkOwn) != 0) {
            second = std::max(second, s.mark);
        }
    }
    REQUIRE(second > 0);
    const auto focus = [&] {
        std::optional<engine::Frame> frame = rig.core.frame();
        REQUIRE(frame.has_value());
        return std::pair(frame->view.uniforms.markFocus, frame->view.uniforms.markFocusDrawn);
    };
    rig.core.present("c1", "draw.focus", R"({"drawing": "d", "item": 1, "meshes": "glass"})");
    CHECK(focus() == std::pair(second + 1, 1u));
    // A close view shows it so too, and a part lit in a colour lit in it.
    rig.core.setAppearance("c1", 3, R"({"id": "lit", "items": [
        {"target": {"names": ["drive", "winding"]}, "lit": "#20c040"}]})");
    rig.core.present("c1", "views.set", R"({"id": "a", "at": [0, 0, 0], "size": 0.002})");
    {
        std::optional<engine::Frame> frame = rig.core.frame();
        REQUIRE(frame.has_value());
        REQUIRE(frame->detail);
        const FrameUniforms& u = frame->detail->view.uniforms;
        CHECK(u.markFocus == second + 1);
        CHECK(u.markFocusDrawn == 1);
        const u32 detailLit = u.litColors[0].y, mainLit = frame->view.uniforms.litColors[0].y;
        CHECK(detailLit == mainLit);
        CHECK(detailLit == (0x20u | 0xc0u << 8 | 0x40u << 16 | 0xffu << 24));
    }
    rig.core.present("c1", "views.clear", "{}");
    rig.core.clearAppearances("c1", "");
    rig.core.present("c2", "draw.focus", "{}"); // another's leaving is not this one's
    CHECK(focus() == std::pair(second + 1, 1u));
    // The kit's focus comes first; left, the session's shows again.
    rig.core.focus("focus", "winding");
    rig.core.settleCamera();
    const auto [kit, drawn] = focus();
    CHECK(kit != 0);
    CHECK(kit != second + 1);
    CHECK(drawn == 0);
    rig.core.focus("focus", "");
    rig.core.settleCamera();
    rig.core.clearAnnotations("");
    REQUIRE(rig.core.frame().has_value());
    u32 now = 0;
    for (const MarkSegment& s : rig.renderer.marks) {
        if ((s.flags & kMarkOwn) != 0) {
            now = std::max(now, s.mark);
        }
    }
    CHECK(focus() == std::pair(now + 1, 1u)); // on its item's mark as the marks change
    // Its hover is taken, and goes, without a frame's trouble.
    rig.core.present("c1", "draw.hover", R"({"drawing": "d", "item": 0})");
    rig.core.present("c1", "draw.hover", "{}");
    // Its drawing cleared, the focus goes with it, and doesn't come back with a drawing set again.
    rig.core.clearDrawings("c1", "d");
    CHECK(focus() == std::pair(0u, 0u));
    rig.core.setDrawing("c1", 2, R"({"id": "d", "items": [
        {"kind": "line", "points": [[0, 0, 0], [10, 0, 0]]},
        {"kind": "line", "points": [[0, 0, 0], [0, 10, 0]]}]})");
    CHECK(focus() == std::pair(0u, 0u));
}

TEST_CASE("framing that turns about its box keeps the view it left, and goes back to it") {
    Rig rig;
    openDrive(rig);
    rig.core.resize(800, 600, 2.0f);
    std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    const simd_float3 eye = frame->view.uniforms.eye;
    const float half = frame->view.uniforms.halfHeight;
    const auto at = [&] {
        rig.core.settleCamera();
        std::optional<engine::Frame> next = rig.core.frame();
        REQUIRE(next.has_value());
        return std::pair(next->view.uniforms.eye, next->view.uniforms.halfHeight);
    };
    rig.core.frameBox(Aabb{simd_make_double3(0, 0, 0), simd_make_double3(1, 1, 1)}, std::nullopt,
                      false, true);
    CHECK(at().second < half);
    // A second framing keeps the first's view, not its own.
    rig.core.frameBox(Aabb{simd_make_double3(2, 2, 2), simd_make_double3(3, 3, 3)},
                      simd_make_double3(1, 0, 0), true, true);
    CHECK(simd_distance(at().first, eye) > 1e-3f);
    rig.core.cameraBack(false);
    const auto [back, backHalf] = at();
    CHECK(simd_distance(back, eye) < 1e-4f * std::max(1.0f, simd_length(eye)));
    CHECK(backHalf == doctest::Approx(half));
    // Kept once: going back again stays.
    rig.core.cameraBack(true);
    CHECK(simd_distance(at().first, back) < 1e-6f * std::max(1.0f, simd_length(eye)));
}

TEST_CASE("a focused item's detail view comes with its frames, and picks pass over its square") {
    Rig rig;
    openDrive(rig);
    rig.core.resize(1600, 1200, 2.0f); // a square of 0.3 of 1200: 360 pixels
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "focus",
        "title": "F", "items": [{"id": "winding", "title": "W",
          "emphasis": [{"target": {"names": ["drive", "winding"]}, "tone": "caution"}],
          "view": {"detail": {"at": [0, 0, 0], "size": 0.001, "letter": "C"}}}]})");
    std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    CHECK(!frame->detail); // not until it is focused

    rig.core.focus("focus", "winding");
    frame = rig.core.frame();
    REQUIRE(frame.has_value());
    REQUIRE(frame->detail);
    const render::DetailFrame& detail = *frame->detail;
    CHECK(detail.side() == 360);
    CHECK(detail.rect.x >= 0.0f);
    CHECK(detail.rect.z <= 1600.0f);
    CHECK(detail.rect.w <= 1200.0f);
    CHECK(detail.view.uniforms.viewport.x == 360.0f);
    CHECK(detail.view.uniforms.perspective == 0);
    CHECK(detail.view.uniforms.halfHeight == doctest::Approx(0.0005f));
    CHECK(detail.view.uniforms.shadowVisibility == 0.0f);
    CHECK(detail.view.uniforms.markFocus == frame->view.uniforms.markFocus);
    CHECK(simd_length(detail.view.uniforms.forward - frame->view.uniforms.forward) < 1e-5f);
    // Its frame and ring among the labels.
    const auto lines = [&] {
        return std::count_if(rig.renderer.labels.begin(), rig.renderer.labels.end(),
                             [](const LabelGlyph& g) { return g.cell == kLabelLine; });
    };
    CHECK(lines() >= 4);

    // What is under the square is not picked: a click there selects nothing, one beside it does.
    const auto click = [&](float x, float y, double at) {
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, x, y, 0, 0, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, x, y, 0, 0, at + 0.05});
    };
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    click(0.5f * (detail.rect.x + detail.rect.z), 0.5f * (detail.rect.y + detail.rect.w), 20.0);
    CHECK(rig.host.summary.selection.occurrences == 0);
    click(800.0f, 600.0f, 21.0);
    CHECK(rig.host.summary.selection.occurrences == 1);
    rig.renderer.pixel.reset();

    // Left, it goes, with its labels.
    rig.core.perform(GeoActionLeaveFocus);
    frame = rig.core.frame();
    REQUIRE(frame.has_value());
    CHECK(!frame->detail);
    CHECK(lines() == 0);
}

TEST_CASE("a program's section shows while it lives, over yours, until you change yours") {
    Rig rig;
    const std::string blob = openDrive(rig);
    const auto cut = [&]() -> simd_float4 {
        rig.core.requestFrame();
        const std::optional<engine::Frame> frame = rig.core.frame();
        REQUIRE(frame.has_value());
        return frame->view.uniforms.sectionPlaneCount == 0 ? simd_float4{}
                                                           : frame->view.uniforms.sectionPlanes[0];
    };
    // Yours across x; a program's across z shows in its place, yours kept.
    rig.core.setSection(cutAcrossX());
    CHECK(cut().x == doctest::Approx(1.0));
    rig.core.present("c1", "section", R"({"planes": [{"point": [0, 0, 0], "normal": [0, 0, 1]}]})");
    CHECK(cut().z == doctest::Approx(1.0));
    // Another's is let be when this one clears; what isn't a section is let be too.
    rig.core.present("c2", "clear", "{}");
    rig.core.present("c1", "section", R"({"planes": [{"point": [0, 0], "normal": [0, 0, 1]}]})");
    CHECK(cut().z == doctest::Approx(1.0));
    // Gone with its session, or cleared with no planes: yours again.
    rig.core.present("c1", "clear", "{}");
    CHECK(cut().x == doctest::Approx(1.0));
    rig.core.present("c1", "section", R"({"planes": [{"point": [0, 0, 0], "normal": [0, 1, 0]}]})");
    CHECK(cut().y == doctest::Approx(1.0));
    rig.core.present("c1", "section", R"({"planes": []})");
    CHECK(cut().x == doctest::Approx(1.0));
    // Yours changed while it shows: yours, and the program's is gone for good.
    rig.core.present("c1", "section", R"({"planes": [{"point": [0, 0, 0], "normal": [0, 1, 0]}]})");
    const GeoPlane tilted{{0, 0, 0}, {1, 1, 0}};
    rig.core.setSectionPlanes({&tilted, 1});
    CHECK(cut().x == doctest::Approx(std::sqrt(0.5)));
    rig.core.setSection(GeoSection{});
    CHECK(simd_equal(cut(), simd_float4{}));
    // A focus's section shows over a program's.
    rig.core.present("c1", "section", R"({"planes": [{"point": [0, 0, 0], "normal": [0, 1, 0]}]})");
    rig.core.setAnnotations(driveFocusLayer());
    rig.core.focus("focus", "winding");
    CHECK(cut().z == doctest::Approx(1.0));
    rig.core.perform(GeoActionLeaveFocus);
    CHECK(cut().y == doctest::Approx(1.0));
    // A file closed takes it.
    rig.core.close();
    const std::string again = openDrive(rig);
    CHECK(simd_equal(cut(), simd_float4{}));
    unlink(blob.c_str());
    unlink(again.c_str());
}

TEST_CASE("your own section comes back after a focus, and replaces the focus's when you set one") {
    Rig rig;
    const std::string blob = openDrive(rig);
    rig.core.setAnnotations(driveFocusLayer());
    GeoSection mine{};
    mine.enabled[0] = true;
    mine.position[0] = 0.5f;
    rig.core.setSection(mine);
    rig.core.focus("focus", "winding");
    std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    REQUIRE(frame->view.uniforms.sectionPlaneCount == 1);
    CHECK(frame->view.uniforms.sectionPlanes[0].z == doctest::Approx(1.0));
    // An item without a section leaves yours.
    rig.core.focus("focus", "gizmo");
    frame = rig.core.frame();
    REQUIRE(frame->view.uniforms.sectionPlaneCount == 1);
    CHECK(frame->view.uniforms.sectionPlanes[0].x == doctest::Approx(1.0));
    rig.core.focus("focus", "winding");
    rig.core.perform(GeoActionLeaveFocus);
    frame = rig.core.frame();
    REQUIRE(frame->view.uniforms.sectionPlaneCount == 1);
    CHECK(frame->view.uniforms.sectionPlanes[0].x == doctest::Approx(1.0));

    // Planes of your own, at any angle; then yours while focused, which the focus leaves alone.
    const GeoPlane tilted{{0, 0, 0}, {1, 1, 0}};
    rig.core.setSectionPlanes({&tilted, 1});
    frame = rig.core.frame();
    REQUIRE(frame->view.uniforms.sectionPlaneCount == 1);
    CHECK(frame->view.uniforms.sectionPlanes[0].x == doctest::Approx(std::sqrt(0.5)));
    rig.core.focus("focus", "winding");
    rig.core.setSection(mine);
    frame = rig.core.frame();
    REQUIRE(frame->view.uniforms.sectionPlaneCount == 1);
    CHECK(frame->view.uniforms.sectionPlanes[0].x == doctest::Approx(1.0));
    rig.core.perform(GeoActionLeaveFocus);
    frame = rig.core.frame();
    CHECK(frame->view.uniforms.sectionPlanes[0].x == doctest::Approx(1.0));
    unlink(blob.c_str());
}

TEST_CASE("focus steps through the items, and ends with its layer") {
    Rig rig;
    const std::string blob = openDrive(rig);
    const usize plainTexels = rig.renderer.paletteTexels;
    rig.core.focus("focus", "winding"); // no layer yet: nothing happens
    CHECK(focusEvents(rig.host).empty());
    rig.core.setAnnotations(driveFocusLayer());
    rig.core.focus("focus", "nothing");
    CHECK(focusEvents(rig.host).empty());
    rig.core.focusStep(-1);
    rig.core.focusStep(1);
    rig.core.focusStep(1);
    rig.core.focusStep(2);
    CHECK(focusEvents(rig.host) == std::vector<std::string>{focusOn("front"), focusOn("winding"),
                                                            focusOn("gizmo"), focusOn("winding")});
    // Sent again, the layer keeps its focus; taken away, the focus ends with it.
    rig.core.setAnnotations(driveFocusLayer());
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.core.focused() == std::pair<std::string, std::string>{"focus", "winding"});
    rig.core.clearAnnotations("focus");
    REQUIRE(rig.core.frame().has_value());
    CHECK(!rig.core.focused());
    CHECK(focusEvents(rig.host).back().empty());
    CHECK(rig.renderer.paletteTexels == plainTexels);
    unlink(blob.c_str());
}

TEST_CASE("a focus never changes your state or your undo, whatever you do meanwhile") {
    // The same actions of yours, once alone and once with a layer shown, sent again and taken
    // away, and its items focused in every context in between. Your state comes out the same, and
    // so does each step of undo back from it.
    using Snapshot = std::pair<std::vector<u32>, std::vector<u8>>; // words, as flags and pages
    const auto run = [](bool layers, u32 seed) {
        Rig rig;
        const std::string blob = openDrive(rig);
        std::mt19937 yours(seed), ours(seed * 7919u);
        const char* items[] = {"winding", "gizmo", "front", "nothing"};
        const GeoAction actions[] = {
            GeoActionClearSelection, GeoActionShowAll,        GeoActionUnghostAll, GeoActionIsolate,
            GeoActionHideSelection,  GeoActionGhostSelection, GeoActionUndo,       GeoActionRedo};
        if (layers) {
            rig.core.setAnnotations(driveFocusLayer());
        }
        for (u32 step = 0; step < 300; ++step) {
            switch (yours() % 3) {
            case 0:
                rig.core.nodeAction(0, yours() % 7, GeoNodeAction(yours() % 5));
                break;
            case 1:
                rig.core.selectNode(0, yours() % 7, yours() % 2 == 0);
                break;
            default:
                rig.core.perform(actions[yours() % 8]);
                break;
            }
            if (layers) {
                switch (ours() % 8) {
                case 0:
                case 1:
                    rig.core.focus("focus", items[ours() % 4]);
                    break;
                case 2:
                    rig.core.focusStep(ours() % 2 == 0 ? 1 : -1);
                    break;
                case 3:
                    rig.core.setFocusContext(GeoFocusContext(ours() % 3));
                    break;
                case 4:
                    rig.core.perform(GeoActionLeaveFocus);
                    break;
                case 5:
                    rig.core.setAnnotations(driveFocusLayer());
                    break;
                case 6:
                    rig.core.clearAnnotations("focus");
                    rig.core.setAnnotations(driveFocusLayer());
                    break;
                default:
                    break;
                }
            }
            rig.core.requestFrame();
            REQUIRE(rig.core.frame().has_value());
        }
        if (layers) {
            CHECK(focusEvents(rig.host).size() > 50); // the focus did move, often
        }
        rig.core.clearAnnotations("");
        std::vector<Snapshot> states;
        for (u32 undo = 0; undo < 40; ++undo) {
            rig.core.requestFrame();
            REQUIRE(rig.core.frame().has_value());
            std::vector<u32> words;
            for (const OccurrenceState& word : rig.renderer.words) {
                words.push_back(word.flags);
                words.push_back(word.facePage);
            }
            states.emplace_back(std::move(words), rig.renderer.faceBytes);
            rig.core.perform(GeoActionUndo);
        }
        unlink(blob.c_str());
        return states;
    };
    for (u32 seed = 1; seed <= 3; ++seed) {
        CAPTURE(seed);
        const std::vector<Snapshot> alone = run(false, seed);
        const std::vector<Snapshot> shown = run(true, seed);
        REQUIRE(alone.size() == shown.size());
        for (usize s = 0; s < alone.size(); ++s) {
            CAPTURE(s);
            CHECK(alone[s].first == shown[s].first);
            CHECK(alone[s].second == shown[s].second);
        }
    }
}

TEST_CASE("a picture focuses an item as the live view does") {
    const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
    const std::string layer = driveFocusLayer();
    const std::string kept = driveFocusLayer(false);
    struct Picture {
        FakeRenderer renderer;
        engine::OffscreenView view;
        std::string error;
        bool ok = false;
    };
    const auto picture = [&](const GeoRenderOptions& options) {
        auto out = std::make_unique<Picture>();
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, out->error), out->error);
        close(fd);
        out->ok = engine::prepareOffscreen(out->renderer, segments, options, out->view, out->error);
        return out;
    };
    GeoRenderOptions options = geo_default_render_options();
    options.width = 64;
    options.height = 48;
    options.annotations = layer.data();
    options.annotations_length = layer.size();
    options.focus = "winding";
    options.focus_context = GeoFocusGlass;

    // Only the winding toned, the rest as glass; cut by its section; seen from its side.
    std::unique_ptr<Picture> focused = picture(options);
    REQUIRE_MESSAGE(focused->ok, focused->error);
    const u32 base = focused->renderer.toneLooks;
    for (u32 o = 0; o < 6; ++o) {
        CHECK((o == 2 ? focused->renderer.looks[o] == base + 1 : quiet(focused->renderer, o)));
        CHECK(((focused->renderer.words[o].flags & kStateGhost) != 0) == (o != 2));
    }
    REQUIRE(focused->view.view.uniforms.sectionPlaneCount == 1);
    CHECK(focused->view.view.uniforms.sectionPlanes[0].z == doctest::Approx(1.0));
    CHECK(focused->view.view.uniforms.forward.x == doctest::Approx(-1.0).epsilon(1e-4));
    // Framed on the winding: as a picture of it alone, from the same side.
    GeoRenderOptions alone = geo_default_render_options();
    alone.width = 64;
    alone.height = 48;
    alone.isolate = "winding";
    alone.azimuth_degrees = 90.0;
    alone.elevation_degrees = 0.0;
    std::unique_ptr<Picture> isolated = picture(alone);
    REQUIRE_MESSAGE(isolated->ok, isolated->error);
    CHECK(focused->view.worldPerPixel == doctest::Approx(isolated->view.worldPerPixel));

    // Hidden: the rest hidden, not ghosted. Quiet, on a face: the housing kept, one face toned.
    options.focus_context = GeoFocusHidden;
    std::unique_ptr<Picture> hidden = picture(options);
    for (u32 o = 0; o < 6; ++o) {
        CHECK(((hidden->renderer.words[o].flags & kStateHidden) != 0) == (o != 2));
        CHECK((hidden->renderer.words[o].flags & kStateGhost) == 0);
    }
    options.focus = "front";
    options.focus_context = GeoFocusQuiet;
    std::unique_ptr<Picture> face = picture(options);
    CHECK(std::count_if(face->renderer.faceBytes.begin(), face->renderer.faceBytes.end(),
                        [](u8 byte) { return (byte >> kFaceToneShift) != 0; }) == 1);
    CHECK(face->view.view.uniforms.sectionPlaneCount == 0);

    // The picture's own section replaces the item's: planes, or an axis cut.
    options.focus = "winding";
    const GeoPlane plane{{20.0, 0.0, 0.0}, {2.0, 0.0, 0.0}};
    options.section_planes = &plane;
    options.section_plane_count = 1;
    std::unique_ptr<Picture> planes = picture(options);
    REQUIRE(planes->view.view.uniforms.sectionPlaneCount == 1);
    CHECK(planes->view.view.uniforms.sectionPlanes[0].x == doctest::Approx(1.0));
    CHECK(planes->view.view.uniforms.sectionPlanes[0].w == doctest::Approx(-20.0));
    options.section_planes = nullptr;
    options.section_plane_count = 0;
    options.section.enabled[1] = true;
    options.section.position[1] = 0.5f;
    std::unique_ptr<Picture> axis = picture(options);
    REQUIRE(axis->view.view.uniforms.sectionPlaneCount == 1);
    CHECK(axis->view.view.uniforms.sectionPlanes[0].y != doctest::Approx(0.0));
    options.section.enabled[1] = false;

    // What it names shows over a picture's isolation, unless the item keeps it hidden.
    options.isolate = "gizmo";
    std::unique_ptr<Picture> revealed = picture(options);
    CHECK((revealed->renderer.words[2].flags & kStateHidden) == 0);
    options.annotations = kept.data();
    options.annotations_length = kept.size();
    std::unique_ptr<Picture> notRevealed = picture(options);
    CHECK((notRevealed->renderer.words[2].flags & kStateHidden) != 0);
    options.isolate = nullptr;
    options.annotations = layer.data();
    options.annotations_length = layer.size();

    // What it can't do, it says.
    options.focus = "nothing";
    CHECK(picture(options)->error == "The annotation layer has no item nothing.");
    options.focus = "winding";
    options.focus_context = GeoFocusContext(3);
    CHECK(!picture(options)->ok);
    options.focus_context = GeoFocusQuiet;
    const GeoPlane flat{{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    options.section_planes = &flat;
    options.section_plane_count = 1;
    CHECK(!picture(options)->ok);
    const GeoPlane seven[7] = {};
    options.section_planes = seven;
    options.section_plane_count = 7;
    CHECK(picture(options)->error == "A section has at most six planes.");
    GeoRenderOptions bare = geo_default_render_options();
    bare.focus = "winding";
    CHECK(picture(bare)->error == "A focus needs an annotation layer.");
    unlink(blob.c_str());
}

TEST_CASE("a picture's section is placed across the whole file, whatever it isolates") {
    // As the live view places it: an isolated part's picture cuts where the app does.
    const std::string blob = test::importDrive(GEO_TEST_WORKER_PATH);
    const auto planeOf = [&](const char* isolate) {
        const int fd = open(blob.c_str(), O_RDONLY);
        REQUIRE(fd >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(fd, segments, error), error);
        close(fd);
        GeoRenderOptions options = geo_default_render_options();
        options.width = 64;
        options.height = 48;
        options.isolate = isolate;
        options.section.enabled[0] = true;
        options.section.position[0] = 0.5f;
        FakeRenderer renderer;
        engine::OffscreenView view;
        REQUIRE_MESSAGE(engine::prepareOffscreen(renderer, segments, options, view, error), error);
        REQUIRE(view.view.uniforms.sectionPlaneCount == 1);
        return view.view.uniforms.sectionPlanes[0];
    };
    const simd_float4 whole = planeOf(nullptr);
    const simd_float4 isolated = planeOf("gizmo");
    CHECK(isolated.w == doctest::Approx(whole.w));
    unlink(blob.c_str());
}

namespace {

// The card's list, as the last GeoEventAnnotationLayers said it.
json::Value lastLayers(const FakeHost& host) {
    for (usize e = host.events.size(); e-- > 0;) {
        if (host.events[e] == GeoEventAnnotationLayers) {
            json::Value list;
            std::string error;
            REQUIRE_MESSAGE(json::parse(host.messages[e], list, error), error);
            return list;
        }
    }
    FAIL("no list of layers");
    return {};
}

} // namespace

TEST_CASE("the Annotations card's list: layers, their items, marks and problems") {
    Rig rig;
    const std::string blob = openDrive(rig);
    rig.core.setAnnotations(test::driveTones());
    json::Value list = lastLayers(rig.host);
    REQUIRE(list["layers"].size() == 1);
    const json::Value& tones = list["layers"][0];
    CHECK(tones["id"].asString() == "tones");
    CHECK(tones["title"].asString() == "Every tone");
    CHECK(tones["shown"].asBool());
    CHECK(tones["resolved"].asBool());
    REQUIRE(tones["items"].size() == 7);
    CHECK(tones["items"][0]["id"].asString() == "stator");
    CHECK(tones["items"][0]["title"].asString() == "Stator_Core");
    CHECK(tones["items"][0]["tone"].asString() == "critical");
    CHECK(tones["items"][5]["tone"].asString() == "reference");
    for (usize i = 0; i < 7; ++i) {
        CHECK_FALSE(tones["items"][i]["problem"].asBool());
    }

    // An item whose target is not there is marked; another layer follows the first.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "more",
        "title": "More", "items": [
          {"id": "a", "title": "A",
           "emphasis": [{"target": {"names": ["drive", "gizmo"]}, "tone": "note"}]},
          {"id": "b", "title": "B", "tone": "accent",
           "emphasis": [{"target": {"names": ["drive", "nothing"]}, "tone": "critical"}]}]})");
    list = lastLayers(rig.host);
    REQUIRE(list["layers"].size() == 2);
    const json::Value& more = list["layers"][1];
    CHECK(more["title"].asString() == "More");
    CHECK(more["items"][0]["tone"].asString() == "note");
    CHECK_FALSE(more["items"][0]["problem"].asBool());
    CHECK(more["items"][1]["tone"].asString() == "accent");
    CHECK(more["items"][1]["problem"].asBool());

    rig.core.showAnnotations("tones", false);
    CHECK_FALSE(lastLayers(rig.host)["layers"][0]["shown"].asBool());
    rig.core.clearAnnotations("tones");
    list = lastLayers(rig.host);
    REQUIRE(list["layers"].size() == 1);
    CHECK(list["layers"][0]["id"].asString() == "more");
    rig.core.close();
    CHECK(lastLayers(rig.host)["layers"].size() == 0);
    unlink(blob.c_str());
}

TEST_CASE(
    "the list shows items by group, the keys step through them so, and the card copies facts") {
    Rig rig;
    const std::string blob = openDrive(rig);
    rig.core.setDetail(kit::kDetailWidth, {0, 0, 100, 0});
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "g", "title": "G",
        "items": [
          {"id": "winding", "title": "W", "group": "Electrical",
            "emphasis": [{"target": {"names": ["drive", "winding"]}, "tone": "caution"}]},
          {"id": "gizmo", "title": "G", "label": "The gizmo",
            "facts": [{"key": "Mass", "value": "12 g"}, {"key": "Count", "value": 3}],
            "emphasis": [{"target": {"names": ["drive", "gizmo"]}, "tone": "partner"}]},
          {"id": "housing", "title": "H", "group": "Electrical",
            "emphasis": [{"target": {"names": ["drive", "housing"]}, "tone": "note"}]}]})");
    REQUIRE(rig.core.frame().has_value());
    // Listed with no group first, then the group's: each with its group and label.
    const json::Value list = lastLayers(rig.host);
    const json::Value& items = list["layers"][0]["items"];
    REQUIRE(items.size() == 3);
    CHECK(items[0]["id"].asString() == "gizmo");
    CHECK(items[0]["label"].asString() == "The gizmo");
    CHECK(items[0]["group"].isNull());
    CHECK(items[1]["id"].asString() == "winding");
    CHECK(items[1]["group"].asString() == "Electrical");
    CHECK(items[2]["id"].asString() == "housing");

    // ] in the list's order; the card counts in it, and copies the facts of an item with any.
    rig.core.focusStep(1);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "g", "item": "gizmo"})");
    CHECK(rig.host.detailFacts == "Mass\t12 g\nCount\t3\n");
    CHECK(std::ranges::find(rig.host.detailTexts, "1 OF 3") != rig.host.detailTexts.end());
    CHECK(std::ranges::find(rig.host.detailTexts, "Copy") != rig.host.detailTexts.end());
    rig.core.focusStep(1);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "g", "item": "winding"})");
    CHECK(rig.host.detailFacts.empty());
    CHECK(std::ranges::find(rig.host.detailTexts, "2 OF 3") != rig.host.detailTexts.end());
    rig.core.focusStep(1);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "g", "item": "housing"})");
    rig.core.focusStep(1);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "g", "item": "gizmo"})");
    rig.core.focusStep(-1);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "g", "item": "housing"})");
    rig.core.focus("g", "");
    CHECK(rig.host.detailFacts.empty());
    unlink(blob.c_str());
}

TEST_CASE("a hidden layer tones nothing, can't be focused, and comes back as it was") {
    Rig rig;
    const std::string blob = openDrive(rig);
    const std::vector<u16> plainLooks = rig.renderer.looks;
    rig.core.setAnnotations(test::driveTones());
    REQUIRE(rig.core.frame().has_value());
    const std::vector<u16> tonedLooks = rig.renderer.looks;
    CHECK(tonedLooks != plainLooks);

    rig.core.showAnnotations("tones", false);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.looks == plainLooks);
    rig.core.focus("tones", "winding");
    CHECK(focusEvents(rig.host).empty());
    rig.core.perform(GeoActionNextItem); // nothing shown to step through
    CHECK(focusEvents(rig.host).empty());
    rig.core.showAnnotations("tones", false); // already hidden: nothing new
    rig.core.showAnnotations("tones", true);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.looks == tonedLooks);

    // Hiding the layer of the item focused ends the focus; stepping passes over a hidden layer.
    rig.core.setAnnotations(driveFocusLayer());
    rig.core.focus("focus", "gizmo");
    CHECK(focusEvents(rig.host).back() == focusOn("gizmo"));
    rig.core.showAnnotations("focus", false);
    REQUIRE(rig.core.frame().has_value());
    CHECK(focusEvents(rig.host).back().empty());
    rig.core.showAnnotations("tones", false);
    rig.core.showAnnotations("focus", true);
    rig.core.perform(GeoActionNextItem);
    CHECK(focusEvents(rig.host).back() == focusOn("winding"));
    rig.core.perform(GeoActionPreviousItem);
    CHECK(focusEvents(rig.host).back() == focusOn("front"));
    unlink(blob.c_str());
}

TEST_CASE("keys step through the items, and through the placements of a part") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "bolts", "title": "Bolts",
            "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "caution"}}]}},
          {{"id": "plate", "title": "Plate",
            "emphasis": [{{"target": {{"names": ["row", "plate"]}}, "tone": "note"}}]}}]}})",
                                        bolt));
    REQUIRE(annotationReports(rig.host).back()["targets"]["ok"].asNumber() == 2);

    // Not focused: placements step nothing.
    rig.core.perform(GeoActionNextPlacement);
    CHECK(focusEvents(rig.host).empty());
    rig.core.perform(GeoActionNextItem);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "bolts"})");

    // Each bolt in turn, on the view's axis, from where the view looks; and round again.
    const auto view = [&] {
        rig.core.requestFrame();
        const std::optional<engine::Frame> frame = rig.core.frame();
        REQUIRE(frame.has_value());
        return frame->view.uniforms;
    };
    const auto centred = [&](double x) {
        const FrameUniforms u = view();
        const simd_float3 center = simd_make_float3(float(x), 2.0f, 6.0f) - u.eye;
        return simd_length(simd_cross(center, u.forward)) < 0.5f;
    };
    const simd_float3 looking = view().forward;
    for (
        const auto& [x, said] : std::vector<std::pair<double, const char*>>{
            {2.0,
             R"({"layer": "row", "item": "bolts", "place": 1, "places": 3, "placement": 1, "placements": 3})"},
            {22.0,
             R"({"layer": "row", "item": "bolts", "place": 2, "places": 3, "placement": 2, "placements": 3})"},
            {42.0,
             R"({"layer": "row", "item": "bolts", "place": 3, "places": 3, "placement": 3, "placements": 3})"},
            {2.0,
             R"({"layer": "row", "item": "bolts", "place": 1, "places": 3, "placement": 1, "placements": 3})"}}) {
        rig.core.perform(GeoActionNextPlacement);
        CHECK(focusEvents(rig.host).back() == said);
        CHECK(centred(x));
        CHECK(simd_distance(view().forward, looking) < 1e-4f);
    }
    rig.core.perform(GeoActionPreviousPlacement);
    CHECK(
        focusEvents(rig.host).back() ==
        R"({"layer": "row", "item": "bolts", "place": 3, "places": 3, "placement": 3, "placements": 3})");
    CHECK(centred(42.0));

    // The plate is one placement: nothing to step through, though it answers, so a program
    // asking waits for nothing. The next item starts again.
    const usize said = focusEvents(rig.host).size();
    rig.core.perform(GeoActionNextItem);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "plate"})");
    rig.core.perform(GeoActionNextPlacement);
    CHECK(focusEvents(rig.host).size() == said + 2);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "plate"})");
    rig.core.perform(GeoActionPreviousItem);
    rig.core.perform(GeoActionPreviousPlacement);
    CHECK(
        focusEvents(rig.host).back() ==
        R"({"layer": "row", "item": "bolts", "place": 3, "places": 3, "placement": 3, "placements": 3})");
    unlink(blob.c_str());
}

TEST_CASE("an item's own places are stepped through in its order, each framed as it says") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    const auto around = [](double x) {
        return std::format(R"({{"min": [{}, 0, 4], "max": [{}, 4, 8]}})", x - 2, x + 2);
    };
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "pairs", "title": "Pairs",
            "emphasis": [{{"target": {{"names": ["row", "plate"]}}, "tone": "note"}}],
            "places": [
              {{"title": "Last bolt", "frame": {}, "from": [0, -1, 0],
                "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "critical"}}]}},
              {{"frame": {}}}]}},
          {{"id": "where", "title": "Where", "places": [{{"title": "Middle", "frame": {}}}]}}]}})",
                                        around(42), bolt, around(2), around(22)));
    REQUIRE(annotationReports(rig.host).back()["targets"]["ok"].asNumber() == 2);
    const auto centred = [&](double x) {
        rig.core.settleCamera();
        rig.core.requestFrame();
        const std::optional<engine::Frame> frame = rig.core.frame();
        REQUIRE(frame.has_value());
        const FrameUniforms& u = frame->view.uniforms;
        const simd_float3 center = simd_make_float3(float(x), 2.0f, 6.0f) - u.eye;
        return simd_length(simd_cross(center, u.forward)) < 0.5f;
    };
    const auto at = [](int place, const char* title) {
        return std::format(R"({{"layer": "row", "item": "pairs", "place": {0}, "places": 2, )"
                           R"("placement": {0}, "placements": 2{1}}})",
                           place, title ? std::format(R"(, "title": "{}")", title) : "");
    };

    // Focused whole: all it tones. Then its places, in its order, each from its own direction or
    // from where the view looks then.
    rig.core.focus("row", "pairs");
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "pairs"})");
    rig.core.perform(GeoActionNextPlacement);
    CHECK(focusEvents(rig.host).back() == at(1, "Last bolt"));
    CHECK(centred(42.0));
    rig.core.requestFrame();
    const simd_float3 forward = rig.core.frame()->view.uniforms.forward;
    CHECK(simd_distance(forward, simd_make_float3(0, 1, 0)) < 1e-3f); // from -y, toward +y
    rig.core.perform(GeoActionNextPlacement);
    CHECK(focusEvents(rig.host).back() == at(2, nullptr));
    CHECK(centred(2.0));
    rig.core.perform(GeoActionNextPlacement);
    CHECK(focusEvents(rig.host).back() == at(1, "Last bolt"));

    // A place by its number; one it hasn't answers as it is; 0 the whole item again.
    rig.core.focusPlace(2);
    CHECK(focusEvents(rig.host).back() == at(2, nullptr));
    const usize said = focusEvents(rig.host).size();
    rig.core.focusPlace(3);
    CHECK(focusEvents(rig.host).size() == said + 1);
    CHECK(focusEvents(rig.host).back() == at(2, nullptr));
    rig.core.focusPlace(0);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "pairs"})");

    // An item with nothing to frame but its places goes to its first at once.
    rig.core.focus("row", "where");
    CHECK(focusEvents(rig.host).back() ==
          R"({"layer": "row", "item": "where", "place": 1, "places": 1, "placement": 1, )"
          R"("placements": 1, "title": "Middle"})");
    CHECK(centred(22.0));
    unlink(blob.c_str());
}

// What each hover event said, in order: an item's {"layer": ..., "item": ...}, "part" for a part,
// or empty for nothing.
std::vector<std::string> hoverEvents(const FakeHost& host) {
    std::vector<std::string> said;
    for (usize e = 0; e < host.events.size(); ++e) {
        if (host.events[e] == GeoEventHoverChanged) {
            said.push_back(!host.messages[e].empty()      ? host.messages[e]
                           : host.nodes[e] != GEO_NO_NODE ? "part"
                                                          : "");
        }
    }
    return said;
}

TEST_CASE("an item hovered in the list shows as its focus would, where the view is") {
    Rig rig;
    const std::string blob = openDrive(rig);
    rig.core.setAnnotations(driveFocusLayer());
    std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    const simd_float3 forward = frame->view.uniforms.forward;
    const u32 base = rig.renderer.toneLooks;
    REQUIRE(rig.renderer.looks[5] == base + 4); // the gizmo, a partner while nothing is focused

    // Its row under the pointer: its tones, the rest quiet, as its focus; said once.
    rig.core.hoverItem("focus", "winding");
    rig.core.hoverItem("focus", "winding");
    CHECK(hoverEvents(rig.host) == std::vector<std::string>{focusOn("winding")});
    frame = rig.core.frame();
    REQUIRE(frame.has_value());
    for (u32 o = 0; o < 6; ++o) {
        CHECK((o == 2 ? rig.renderer.looks[o] == base + 1 : quiet(rig.renderer, o)));
    }
    // Nothing focused, nothing moved, and no section: it is only a look.
    CHECK(focusEvents(rig.host).empty());
    CHECK(simd_distance(frame->view.uniforms.forward, forward) < 1e-4f);
    CHECK(frame->view.uniforms.sectionPlaneCount == 0);

    // Off it, the layer's own look again.
    rig.core.hoverItem("", "");
    CHECK(hoverEvents(rig.host).back().empty());
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.looks[5] == base + 4);
    CHECK(rig.renderer.looks[2] == base + 1);

    // An item of no layer shown is no item to hover.
    const usize said = hoverEvents(rig.host).size();
    rig.core.hoverItem("focus", "nothing");
    CHECK(hoverEvents(rig.host).size() == said);

    // While another is focused, it is said, and the focus keeps its look; left, the item still
    // hovered shows.
    rig.core.focus("focus", "front");
    rig.core.hoverItem("focus", "winding");
    CHECK(hoverEvents(rig.host).back() == focusOn("winding"));
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    for (u32 o = 0; o < 6; ++o) {
        CHECK(quiet(rig.renderer, o));
    }
    rig.core.perform(GeoActionLeaveFocus);
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.looks[2] == base + 1);
    CHECK(quiet(rig.renderer, 5));
    unlink(blob.c_str());
}

TEST_CASE("an item's marks or pin under the pointer show it as its focus would, said once") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "axes", "title": "Axes", "shapes": [
            {{"kind": "axis", "from": [2, 2, 0], "to": [2, 2, 12], "in": {{"part": "#{}"}}}}]}},
          {{"id": "plate", "title": "Plate", "label": "Plate",
            "emphasis": [{{"target": {{"names": ["row", "plate"]}}, "tone": "caution"}}]}}]}})",
                                        bolt));
    REQUIRE(rig.core.frame().has_value());
    const auto move = [&](double x, double y, double at) {
        rig.core.pointer({GeoPointerMove, GeoButtonLeft, float(x), float(y), 0, 0, at});
        rig.core.requestFrame();
        return rig.core.frame();
    };
    // On a mark: its item, the others beside it.
    rig.renderer.pixel = render::PixelHit{kMarkIdBase + 0, 10.0};
    std::optional<engine::Frame> frame = move(20, 20, 1.0);
    REQUIRE(frame.has_value());
    CHECK(hoverEvents(rig.host) == std::vector<std::string>{R"({"layer": "row", "item": "axes"})"});
    CHECK(frame->view.uniforms.markFocus == 1);
    CHECK(quiet(rig.renderer, 0)); // the plate's tone waits

    // From the mark to a part: said once, as the part.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    frame = move(30, 20, 2.0);
    REQUIRE(frame.has_value());
    REQUIRE(hoverEvents(rig.host).size() == 2);
    CHECK(hoverEvents(rig.host).back() == "part");
    CHECK(frame->view.uniforms.markFocus == 0);

    // A click on the mark focuses it, and another leaves it: under the pointer still, the item
    // doesn't show as if focused again until the pointer has left it.
    rig.renderer.pixel = render::PixelHit{kMarkIdBase + 0, 10.0};
    REQUIRE(move(20, 20, 3.0).has_value());
    const auto click = [&](double at) {
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, 20, 20, 0, 0, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, 20, 20, 0, 0, at + 0.05});
        rig.core.requestFrame();
        return rig.core.frame();
    };
    REQUIRE(click(4.0).has_value());
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "axes"})");
    frame = click(5.0);
    REQUIRE(frame.has_value());
    CHECK(focusEvents(rig.host).back().empty());
    CHECK(frame->view.uniforms.markFocus == 0);
    rig.renderer.pixel.reset();
    REQUIRE(move(25, 25, 6.0).has_value());
    rig.renderer.pixel = render::PixelHit{kMarkIdBase + 0, 10.0};
    frame = move(20, 20, 7.0);
    REQUIRE(frame.has_value());
    CHECK(frame->view.uniforms.markFocus == 1);
    unlink(blob.c_str());
}

TEST_CASE("marks go to the renderer only while some layer draws them, and a click focuses") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    // Tones alone: no marks, and nothing sent for them.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "tones",
        "title": "Tones", "items": [{"id": "plate", "title": "Plate",
          "emphasis": [{"target": {"names": ["row", "plate"]}, "tone": "note"}]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.markSyncs == 0);

    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "axes", "title": "Axes", "shapes": [
            {{"kind": "axis", "from": [2, 2, 0], "to": [2, 2, 12], "in": {{"part": "#{}"}}}}]}}]}})",
                                        bolt));
    const std::optional<engine::Frame> drawn = rig.core.frame();
    REQUIRE(drawn.has_value());
    CHECK(rig.renderer.markSyncs == 1);
    CHECK(rig.renderer.marks.size() == 3 * 3); // an axis and its end-on cross, at each bolt
    CHECK(drawn->view.uniforms.markFocus == 0);

    // A click on a mark focuses its item, and frames its marks; one more leaves it.
    rig.renderer.pixel = render::PixelHit{kMarkIdBase + 0, 10.0};
    const usize selections =
        std::count(rig.host.events.begin(), rig.host.events.end(), GeoEventSelectionChanged);
    const auto click = [&](double at) {
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, 20, 20, 0, 0, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, 20, 20, 0, 0, at + 0.05});
    };
    click(10.0);
    REQUIRE_FALSE(focusEvents(rig.host).empty());
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "axes"})");
    rig.core.requestFrame();
    const std::optional<engine::Frame> focusedFrame = rig.core.frame();
    REQUIRE(focusedFrame.has_value());
    CHECK(focusedFrame->view.uniforms.markFocus == 1);
    click(11.0);
    CHECK(focusEvents(rig.host).back().empty());
    // Nothing was selected by either click: a mark is no surface.
    CHECK(usize(std::count(rig.host.events.begin(), rig.host.events.end(),
                           GeoEventSelectionChanged)) == selections);

    // Taken away, the renderer lets them go.
    rig.core.clearAnnotations("row");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.markSyncs == 2);
    CHECK(rig.renderer.marks.empty());
    unlink(blob.c_str());
}

TEST_CASE("a drawing's text shows in the view with no pin or layer, and goes with the drawing") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labels.empty());
    // Text on the view, in the model, and a legend's: laid out though nothing else is. The view
    // laid labels out only for pins and the kit's texts, so a drawing's own text never showed.
    rig.core.setDrawing("c1", 1, R"({"id": "words", "items": [
        {"kind": "text", "at": [40, 40], "anchor": "view", "text": "Plain"},
        {"kind": "text", "at": [2, 2, 6], "text": "Here"},
        {"kind": "legend", "at": [40, 80], "range": [0, 1], "title": "Key"}]})");
    REQUIRE(rig.core.frame().has_value());
    // Plain, Here, Key and the legend's five values, a glyph a letter or digit.
    CHECK(rig.renderer.labels.size() >= 5 + 4 + 3 + 5);
    rig.core.clearDrawings("c1", "");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labels.empty());
}

TEST_CASE("drawings: after the kit's marks, their owners' to hear of, theirs to clear") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "axes", "title": "Axes", "shapes": [
            {{"kind": "axis", "from": [2, 2, 0], "to": [2, 2, 12], "in": {{"part": "#{}"}}}}]}}]}})",
                                        bolt));
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.renderer.marks.size() == 9);
    const auto drawingReport = [&] {
        for (usize e = rig.host.events.size(); e-- > 0;) {
            if (rig.host.events[e] == GeoEventDrawing) {
                return std::pair(rig.host.dones[e], rig.host.messages[e]);
            }
        }
        return std::pair(0u, std::string());
    };

    // Refused whole: why, for the request it was.
    rig.core.setDrawing("c1", 7, R"({"items": []})");
    CHECK(drawingReport() ==
          std::pair(7u, std::string(R"({"owner": "c1", "error": "The drawing has no id."})")));

    // A line, dashed; a point; one item it can't read, kept in its place and said.
    rig.core.setDrawing("c1", 8, R"({"id": "probe", "items": [
        {"kind": "line", "points": [[0, 0, 0], [10, 0, 0]], "color": "#ff8000", "pattern": "dashed"},
        {"kind": "point", "at": [5, 5, 5], "size": 8},
        {"kind": "arc"}]})");
    const auto [request, report] = drawingReport();
    CHECK(request == 8);
    CHECK(report.starts_with(
        R"({"owner": "c1", "drawing": "probe", "items": 3, "drawn": 2, "skipped": ["Item 2: )"));
    std::optional<engine::Frame> frame = rig.core.frame();
    REQUIRE(frame.has_value());
    // The pattern first, where the line finds it; the kit's marks; then the drawing's.
    REQUIRE(rig.renderer.marks.size() == 1 + 9 + 2);
    CHECK(((rig.renderer.marks[0].flags >> kMarkStrokeShift) & 0x7u) == kStrokeNone);
    for (usize s = 1; s < 10; ++s) {
        CHECK((rig.renderer.marks[s].flags & kMarkOwn) == 0);
        CHECK(rig.renderer.marks[s].mark == 0);
    }
    const MarkSegment& line = rig.renderer.marks[10];
    CHECK((line.flags & kMarkOwn) != 0);
    CHECK((line.flags & kMarkToneColor) == 0);
    CHECK(line.mark == 1);
    CHECK((line.look & kMarkPatternMask) == 1);
    CHECK(line.color == 0xFF0080FFu); // RGBA8, little-endian: ff, 80, 00, ff
    const MarkSegment& dot = rig.renderer.marks[11];
    CHECK(((dot.flags >> kMarkStrokeShift) & 0x7u) == kStrokeDot);
    CHECK(dot.mark == 2);
    CHECK(dot.b.w == 8.0f);

    // Hovered, the drawing's item is said with its owner; the kit hears nothing of it.
    const auto move = [&](double x, double y, double at) {
        rig.core.pointer({GeoPointerMove, GeoButtonLeft, float(x), float(y), 0, 0, at});
        rig.core.requestFrame();
        return rig.core.frame();
    };
    rig.renderer.pixel = render::PixelHit{kMarkIdBase + 1, 10.0};
    frame = move(20, 20, 1.0);
    REQUIRE(frame.has_value());
    CHECK(hoverEvents(rig.host).back() == R"({"owner": "c1", "drawing": "probe", "item": 0})");
    // A click on it focuses nothing, selects nothing.
    const usize selections =
        std::count(rig.host.events.begin(), rig.host.events.end(), GeoEventSelectionChanged);
    rig.core.pointer({GeoPointerDown, GeoButtonLeft, 20, 20, 0, 0, 2.0});
    rig.core.pointer({GeoPointerUp, GeoButtonLeft, 20, 20, 0, 0, 2.05});
    CHECK(focusEvents(rig.host).empty());
    CHECK(usize(std::count(rig.host.events.begin(), rig.host.events.end(),
                           GeoEventSelectionChanged)) == selections);
    // Picked, the same.
    rig.core.ask(21, GeoAskPick, 20, 20);
    CHECK(rig.host.answers.back().json == R"({"owner": "c1", "drawing": "probe", "item": 0})");
    // The kit's own item, still the kit's.
    rig.renderer.pixel = render::PixelHit{kMarkIdBase + 0, 10.0};
    REQUIRE(move(30, 20, 3.0).has_value());
    CHECK(hoverEvents(rig.host).back() == R"({"layer": "row", "item": "axes"})");

    // Another owner's clear takes nothing; set again by its owner, it is replaced, not added.
    rig.core.clearDrawings("c2", "");
    rig.core.setDrawing("c1", 9, R"({"id": "probe", "items": [
        {"kind": "text", "at": [0, 0, 0], "text": "Here", "anchor": "model"}]})");
    rig.renderer.pixel.reset();
    REQUIRE(move(25, 25, 4.0).has_value());
    CHECK(rig.renderer.marks.size() == 9); // text is labels, not segments
    CHECK(drawingReport().second ==
          R"({"owner": "c1", "drawing": "probe", "items": 1, "drawn": 1})");

    // The kit's layer going leaves the drawing; the owner's clear takes it.
    rig.core.clearAnnotations("row");
    rig.core.setDrawing("c1", 10, R"({"id": "probe", "items": [
        {"kind": "line", "points": [[0, 0, 0], [10, 0, 0]]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.marks.size() == 1);
    rig.core.clearDrawings("c1", "");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.marks.empty());

    // Drawings go with the files they were drawn over, as layers do, and that is said.
    rig.core.setDrawing("c1", 11, R"({"id": "probe", "items": [
        {"kind": "line", "points": [[0, 0, 0], [10, 0, 0]]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.marks.size() == 1);
    rig.core.close();
    CHECK(drawingReport() == std::pair(0u, std::string(R"({"cleared": true})")));
    rig.core.frame();
    CHECK(rig.renderer.marks.empty());
    unlink(blob.c_str());
}

TEST_CASE("appearances: over the person's state and the kit's tones, their owners' to clear") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    REQUIRE(rig.core.frame().has_value());
    const std::vector<u16> plain = rig.renderer.looks;
    REQUIRE(plain.size() == 4); // three bolts, then the plate
    const auto report = [&] {
        for (usize e = rig.host.events.size(); e-- > 0;) {
            if (rig.host.events[e] == GeoEventDrawing) {
                return std::pair(rig.host.dones[e], rig.host.messages[e]);
            }
        }
        return std::pair(0u, std::string());
    };
    // The plate's first face, by the file's id for it, read from the file as the viewer opened it.
    scene::Scene opened;
    {
        const int in = open(blob.c_str(), O_RDONLY);
        REQUIRE(in >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(in, segments, error), error);
        close(in);
        scene::Document& added = opened.document(opened.addDocument());
        for (std::shared_ptr<scene::Segment>& segment : segments) {
            REQUIRE_MESSAGE(added.add(std::move(segment), error), error);
        }
    }
    const scene::Document& document = opened.document(0);
    const u32 plate = document.model().occurrences[3].definition;
    REQUIRE(plate != document.model().occurrences[0].definition);
    const format::DefinitionRecord* geometry = document.geometry(plate);
    REQUIRE(geometry != nullptr);
    const u32 faceId = document.geometrySegment(plate)->view().faces[geometry->firstFace].sourceId;
    REQUIRE(faceId != 0);

    // Refused whole: why, for the request it was.
    rig.core.setAppearance("c1", 2, R"({"id": "a"})");
    CHECK(
        report() ==
        std::pair(2u, std::string(R"({"owner": "c1", "error": "The appearance has no items."})")));

    // The bolts red at half opacity and lit; the plate's face toned and hidden.
    rig.core.setAppearance("c1", 3,
                           std::format(R"({{"id": "a", "items": [
        {{"target": {{"part": "#{}"}}, "colour": "#ff0000", "opacity": 0.5, "lit": true}},
        {{"target": {{"names": ["row", "plate"], "faces": ["#{}"]}}, "tone": "critical",
          "hidden": true}}]}})",
                                       bolt, faceId));
    CHECK(report() ==
          std::pair(
              3u, std::string(R"({"owner": "c1", "appearance": "a", "items": 2, "applied": 2})")));
    REQUIRE(rig.core.frame().has_value());
    const std::array<u32, 3> red =
        render::ownTexels(render::styleNamed(render::StyleName::Illustration), 0x0000FFu);
    const auto boltsShown = [&] {
        for (u32 o = 0; o < 3; ++o) {
            // A look of its own, past the tones': red, its opacity in its first texel's alpha.
            const u32 look = rig.renderer.looks[o] & kLookIndex;
            CHECK(look >= rig.renderer.toneLooks + 7);
            REQUIRE(look * 3 + 2 < rig.renderer.paletteWords.size());
            CHECK(rig.renderer.paletteWords[look * 3] == ((red[0] & 0x00FFFFFFu) | 128u << 24));
            CHECK(rig.renderer.paletteWords[look * 3 + 1] == red[1]);
            // Faded, so the ghosts' pass draws it, though it is no ghost, and lit: in the
            // renderer's copy alone.
            CHECK((rig.renderer.words[o].flags & (kStateGhost | kStateFaded | kStateLit)) ==
                  (kStateFaded | kStateLit));
        }
    };
    boltsShown();
    CHECK(rig.renderer.looks[3] == plain[3]);
    const auto plateFace = [&] {
        return rig.renderer.faceBytes[rig.renderer.words[3].facePage + 0];
    };
    CHECK((plateFace() & kStateHidden) != 0);
    CHECK(((plateFace() >> kFaceToneShift) & kFaceToneCodes) ==
          annotate::toneCode(annotate::Tone::Critical));
    CHECK((rig.renderer.words[3].flags & (kStateHidden | kStateGhost | kStateLit)) == 0);

    // A layer toning the bolts: the extension's colour is over it.
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [{{"id": "b", "title": "Bolts",
          "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "caution"}}]}}]}})",
                                        bolt));
    REQUIRE(rig.core.frame().has_value());
    boltsShown();

    // Another owner's clear takes nothing; the owner's own takes it, and the layer's tone shows.
    rig.core.clearAppearances("c2", "");
    rig.core.frame(); // nothing changed, so no frame is due
    boltsShown();
    rig.core.clearAppearances("c1", "a");
    REQUIRE(rig.core.frame().has_value());
    for (u32 o = 0; o < 3; ++o) {
        CHECK(rig.renderer.looks[o] ==
              rig.renderer.toneLooks + annotate::toneCode(annotate::Tone::Caution) - 1);
        CHECK((rig.renderer.words[o].flags & (kStateGhost | kStateLit)) == 0);
    }
    CHECK((plateFace() & kStateHidden) == 0);

    // Appearances go with the files they were over, and that is said, as drawings' going is.
    rig.core.setAppearance("c1", 4,
                           std::format(R"({{"id": "a", "items": [
        {{"target": {{"part": "#{}"}}, "hidden": true}}]}})",
                                       bolt));
    REQUIRE(rig.core.frame().has_value());
    CHECK((rig.renderer.words[0].flags & kStateHidden) != 0);
    rig.core.close();
    CHECK(report() == std::pair(0u, std::string(R"({"cleared": true})")));
    unlink(blob.c_str());
}

TEST_CASE("hooks: hover and a click asked of a program, answered in time, or done as without it") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    REQUIRE(rig.core.frame().has_value());
    const std::vector<u16> plain = rig.renderer.looks;
    REQUIRE(plain.size() == 4); // three bolts, then the plate
    // The pick ids of the first bolt's and the plate's first faces.
    scene::Scene opened;
    {
        const int in = open(blob.c_str(), O_RDONLY);
        REQUIRE(in >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(in, segments, error), error);
        close(in);
        scene::Document& added = opened.document(opened.addDocument());
        for (std::shared_ptr<scene::Segment>& segment : segments) {
            REQUIRE_MESSAGE(added.add(std::move(segment), error), error);
        }
    }
    const u32 boltId = opened.document(0).idBase(0) + 1;
    const u32 plateId = opened.document(0).idBase(3) + 1;
    struct Asked {
        u32 ask;
        u32 hook;
        std::string under;
    };
    const auto asked = [&] {
        std::vector<Asked> out;
        for (usize e = 0; e < rig.host.events.size(); ++e) {
            if (rig.host.events[e] == GeoEventHookAsk) {
                out.push_back({rig.host.dones[e], rig.host.totals[e], rig.host.messages[e]});
            }
        }
        return out;
    };
    bool shownLit = false; // as the last frame drew it: no frame is drawn while nothing changes
    const auto lit = [&] {
        if (const std::optional<engine::Frame> frame = rig.core.frame()) {
            shownLit = frame->view.uniforms.hoverEnd != frame->view.uniforms.hoverFirst;
        }
        return shownLit;
    };
    const auto move = [&](u32 id, double at) {
        rig.renderer.pixel = render::PixelHit{id, 10.0};
        rig.core.pointer({GeoPointerMove, GeoButtonNone, 100, 100, 0, 0, at});
    };
    const auto click = [&](u32 id, double at, u32 modifiers = 0) {
        rig.renderer.pixel = render::PixelHit{id, 10.0};
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, 100, 100, 0, modifiers, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, 100, 100, 0, modifiers, at + 0.05});
    };

    rig.core.setHooks(GeoHookHover | GeoHookClick);
    // Over the first bolt: what is under is asked, and nothing is lit until the answer.
    move(boltId, 1.0);
    CHECK_FALSE(lit());
    REQUIRE(asked().size() == 1);
    CHECK(asked()[0].hook == GeoHookHover);
    CHECK(asked()[0].under.starts_with(R"({"document": 0, "node": )"));
    CHECK(asked()[0].under.ends_with(R"(, "face": 0})"));
    // Its answer lights the plate in red, as an appearance of its own; the bolt stays unlit.
    rig.core.answerHook("c1", asked()[0].ask,
                        R"({"show": [{"target": {"names": ["row", "plate"]}, "colour": "#ff0000",
                                      "lit": true}]})");
    CHECK_FALSE(lit());
    CHECK((rig.renderer.words[3].flags & kStateLit) != 0);
    CHECK(rig.renderer.looks[3] != plain[3]);
    rig.host.time += 1.0; // answered, it is never past its time
    CHECK_FALSE(lit());

    // Over the plate: asked again, and the answer before goes. Unanswered in 50 ms, the default.
    move(plateId, 2.0);
    CHECK_FALSE(lit());
    REQUIRE(asked().size() == 2);
    CHECK((rig.renderer.words[3].flags & kStateLit) == 0);
    CHECK(rig.renderer.looks[3] == plain[3]);
    rig.host.time += 0.06;
    CHECK(lit());
    // Late, an answer still shows, the pointer being where it was asked: here, nothing.
    rig.core.answerHook("c1", asked()[1].ask, "{}");
    CHECK_FALSE(lit());
    // One for an ask gone by is nothing.
    rig.core.answerHook("c1", asked()[0].ask,
                        R"({"show": [{"target": {"part": "#)" + std::to_string(bolt) +
                            R"("}, "lit": true}]})");
    CHECK_FALSE(lit());
    CHECK((rig.renderer.words[0].flags & kStateLit) == 0);

    // A click is asked, and selects nothing until the answer: here, every bolt.
    click(plateId, 3.0);
    REQUIRE(asked().size() == 3);
    CHECK(asked()[2].hook == GeoHookClick);
    CHECK(rig.host.summary.selection.occurrences == 0);
    rig.core.answerHook("c1", asked()[2].ask,
                        std::format(R"({{"select": [{{"part": "#{}"}}]}})", bolt));
    rig.core.frame();
    CHECK(rig.host.summary.selection.occurrences == 3);
    // Answered with the default, it selects what is under, as without the hook.
    click(plateId, 4.0);
    rig.core.answerHook("c1", asked().back().ask, R"({"default": true})");
    rig.core.frame();
    CHECK(rig.host.summary.selection.occurrences == 1);
    // Unanswered in 200 ms, the same; shift is said, and extends.
    click(boltId, 5.0, GeoModifierShift);
    CHECK(asked().back().under.ends_with(R"(, "shift": true})"));
    rig.host.time += 0.25;
    rig.core.frame();
    CHECK(rig.host.summary.selection.occurrences == 2);

    // Answered with the default and a show: the kit's own hover, and the show as well.
    move(boltId, 5.5);
    REQUIRE(asked().back().hook == GeoHookHover);
    CHECK_FALSE(lit());
    rig.core.answerHook("c1", asked().back().ask,
                        R"({"default": true, "show": [{"target": {"names": ["row", "plate"]},
                                                       "colour": "#ff0000"}]})");
    CHECK(lit());
    CHECK(rig.renderer.looks[3] != plain[3]);
    rig.core.answerHook("c1", asked().back().ask, R"({"default": true})"); // answered once
    CHECK(rig.renderer.looks[3] != plain[3]);

    // Answered by nobody, a click acts at once and nothing is asked.
    rig.core.setHooks(0);
    const usize asks = asked().size();
    click(plateId, 6.0);
    rig.core.frame();
    CHECK(rig.host.summary.selection.occurrences == 1);
    move(boltId, 7.0);
    CHECK(lit());
    CHECK(asked().size() == asks);
    unlink(blob.c_str());
}

TEST_CASE("hooks scoped to a session's own: asked over its items and targets alone, by body") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    REQUIRE(rig.core.frame().has_value());
    scene::Scene opened;
    {
        const int in = open(blob.c_str(), O_RDONLY);
        REQUIRE(in >= 0);
        std::vector<std::shared_ptr<scene::Segment>> segments;
        std::string error;
        REQUIRE_MESSAGE(scene::openCacheFile(in, segments, error), error);
        close(in);
        scene::Document& added = opened.document(opened.addDocument());
        for (std::shared_ptr<scene::Segment>& segment : segments) {
            REQUIRE_MESSAGE(added.add(std::move(segment), error), error);
        }
    }
    const u32 boltId = opened.document(0).idBase(0) + 1; // its first face, then its second
    const u32 plateId = opened.document(0).idBase(3) + 1;
    struct Asked {
        u32 ask;
        u32 hook;
        std::string under;
    };
    const auto asked = [&] {
        std::vector<Asked> out;
        for (usize e = 0; e < rig.host.events.size(); ++e) {
            if (rig.host.events[e] == GeoEventHookAsk) {
                out.push_back({rig.host.dones[e], rig.host.totals[e], rig.host.messages[e]});
            }
        }
        return out;
    };
    std::optional<engine::Frame> last;
    bool shownLit = false;
    const auto lit = [&] {
        if (std::optional<engine::Frame> frame = rig.core.frame()) {
            shownLit = frame->view.uniforms.hoverEnd != frame->view.uniforms.hoverFirst;
            last = std::move(frame);
        }
        return shownLit;
    };
    // Hover is found as a frame is drawn.
    const auto move = [&](u32 id, double at) {
        rig.renderer.pixel = render::PixelHit{id, 10.0};
        rig.core.pointer({GeoPointerMove, GeoButtonNone, 100, 100, 0, 0, at});
        lit();
    };
    const auto click = [&](u32 id, double at) {
        rig.renderer.pixel = render::PixelHit{id, 10.0};
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, 100, 100, 0, 0, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, 100, 100, 0, 0, at + 0.05});
    };

    // c1 answers hover and clicks over the bolts it names; c3 hover over its own layers' and
    // drawings' items.
    rig.core.setHooks(GeoHookHover | GeoHookClick);
    rig.core.setHookScopes(std::format(
        R"([{{"owner": "c1", "points": ["hover", "click"], "scope": "own",
             "targets": [{{"part": "#{}"}}]}},
           {{"owner": "c3", "points": ["hover"], "scope": "own"}}])",
        bolt));

    // Over the plate, which no scope takes in: nothing asked, lit at once.
    move(plateId, 1.0);
    CHECK(lit());
    CHECK(asked().empty());

    // Over a bolt: asked of c1 alone, by body, so without its face.
    move(boltId, 2.0);
    CHECK_FALSE(lit());
    REQUIRE(asked().size() == 1);
    CHECK(asked()[0].under.starts_with(R"({"document": 0, "node": )"));
    CHECK(asked()[0].under.ends_with(R"(, "for": ["c1"]})"));
    CHECK(asked()[0].under.find("face") == std::string::npos);
    // Its answer lights the bolt in a colour of its own.
    rig.core.answerHook(
        "c1", asked()[0].ask,
        std::format(R"({{"show": [{{"target": {{"part": "#{}"}}, "lit": "#2060d0"}}]}})", bolt));
    lit();
    REQUIRE(last.has_value());
    const u32 index = (rig.renderer.words[0].flags & kStateLitColorMask) >> kStateLitColorShift;
    CHECK((rig.renderer.words[0].flags & kStateLit) != 0);
    CHECK(index == 1);
    CHECK(last->view.uniforms.litColors[0][1] == 0xFFD06020u);
    CHECK(last->view.uniforms.litColors[0][2] == 0u);

    // Another face of the same bolt: not asked again, and the answer stays.
    move(boltId + 1, 3.0);
    CHECK(asked().size() == 1);
    CHECK((rig.renderer.words[0].flags & kStateLit) != 0);

    // A click on the plate is the viewer's at once; on a bolt, c1's to answer.
    click(plateId, 4.0);
    rig.core.frame();
    CHECK(asked().size() == 1);
    CHECK(rig.host.summary.selection.occurrences == 1);
    click(boltId, 5.0);
    REQUIRE(asked().size() == 2);
    CHECK(asked()[1].hook == GeoHookClick);
    CHECK(asked()[1].under.ends_with(R"(, "face": 0, "for": ["c1"]})"));
    rig.core.answerHook("c1", asked()[1].ask, R"({"default": true})");

    // The Annotations list's row of c3's layer: asked of c3, as the pointer over it would be.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "c3:checks",
        "title": "Checks", "items": [{"id": "b", "title": "Bolts"}]})");
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "notes",
        "title": "Notes", "items": [{"id": "n", "title": "Note"}]})");
    lit();
    usize count = asked().size();
    rig.core.hoverItem("c3:checks", "b");
    REQUIRE(asked().size() == count + 1);
    CHECK(asked().back().hook == GeoHookHover);
    CHECK(asked().back().under == R"({"layer": "c3:checks", "item": "b", "for": ["c3"]})");
    // Another's layer's row: nothing asked.
    rig.core.hoverItem("notes", "n");
    CHECK(asked().size() == count + 1);
    rig.core.hoverItem("", "");

    // Its own drawing's item under the pointer: asked of c3; another's, of nobody. The layers go
    // first, so the drawings' items are the only marks.
    rig.core.clearAnnotations("c3:checks");
    rig.core.clearAnnotations("notes");
    rig.core.setDrawing("c3", 1, R"({"id": "d", "items": [{"kind": "point", "at": [0, 0, 0]}]})");
    rig.core.setDrawing("c4", 2, R"({"id": "d", "items": [{"kind": "point", "at": [0, 0, 0]}]})");
    lit();
    count = asked().size();
    move(kMarkIdBase + 0, 6.0);
    REQUIRE(asked().size() == count + 1);
    CHECK(asked().back().under == R"({"owner": "c3", "drawing": "d", "item": 0, "for": ["c3"]})");
    move(kMarkIdBase + 1, 7.0);
    CHECK(asked().size() == count + 1);

    // Asked from face to face where a scope says so, the answer shown staying meanwhile.
    rig.core.setHookScopes(std::format(
        R"([{{"owner": "c1", "points": ["hover"], "scope": "own", "faces": true,
             "targets": [{{"part": "#{}"}}]}}])",
        bolt));
    count = asked().size();
    move(boltId, 8.0);
    REQUIRE(asked().size() == count + 1);
    CHECK(asked().back().under.ends_with(R"(, "face": 0, "for": ["c1"]})"));
    rig.core.answerHook(
        "c1", asked().back().ask,
        std::format(R"({{"show": [{{"target": {{"part": "#{}"}}, "lit": true}}]}})", bolt));
    lit();
    move(boltId + 1, 9.0);
    REQUIRE(asked().size() == count + 2);
    CHECK(asked().back().under.ends_with(R"(, "face": 1, "for": ["c1"]})"));
    lit();
    CHECK((rig.renderer.words[0].flags & kStateLit) != 0);

    // Unscoped, as before 0.13: everything asked, and no one said.
    rig.core.setHookScopes("");
    move(plateId, 10.0);
    REQUIRE(asked().size() == count + 3);
    CHECK(asked().back().under.find("for") == std::string::npos);
    unlink(blob.c_str());
}

TEST_CASE("hooks: the card, a program's rows, asked as the selection changes") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    rig.core.setDetail(kit::kDetailWidth, {0, 0, 100, 0});
    REQUIRE(rig.core.frame().has_value());
    CHECK_FALSE(rig.host.detailShown); // nothing focused: no card of the viewer's
    const auto asked = [&] {
        std::vector<std::pair<u32, std::string>> out;
        for (usize e = 0; e < rig.host.events.size(); ++e) {
            if (rig.host.events[e] == GeoEventHookAsk && rig.host.totals[e] == GeoHookCard) {
                out.emplace_back(rig.host.dones[e], rig.host.messages[e]);
            }
        }
        return out;
    };
    const auto has = [&](std::string_view text) {
        return std::find(rig.host.detailTexts.begin(), rig.host.detailTexts.end(), text) !=
               rig.host.detailTexts.end();
    };
    const std::string card = R"({"title": "The row", "program": "linter", "rows": [
        {"kind": "value", "key": "Bolts", "value": "3"},
        {"kind": "toggle", "id": "thin", "label": "Thin walls", "on": false}]})";

    // Registered, the card is asked at once, about the selection and the focus: none.
    rig.core.setHooks(GeoHookCard);
    REQUIRE(asked().size() == 1);
    CHECK(asked()[0].second == R"({"selection": {"count": 0, "selected": []}})");
    rig.core.answerHook("c4", asked()[0].first, card);
    CHECK(rig.host.detailShown);
    CHECK(has("LINTER")); // who says so, as the Programs view names it
    CHECK(has("The row"));
    CHECK(has("Bolts"));
    CHECK(rig.host.detailFacts.empty()); // no facts of the kit's to copy

    // Its toggle, used: its program is told, the card's panel named.
    u32 toggle = 0;
    for (const GeoGalleryItem& item : rig.host.detailItems) {
        if (item.target_kind == GeoTargetProgram) {
            toggle = item.target;
        }
    }
    REQUIRE(toggle != 0);
    rig.core.useProgram(toggle);
    CHECK(rig.host.last(GeoEventProgramCommand) ==
          R"({"client": 4, "command": "thin", "panel": "card", "value": true})");

    // The selection changes: asked again, and the card stays as it was until the answer, or its
    // time; then the viewer's, here none. Late, an answer still shows.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.pointer({GeoPointerDown, GeoButtonLeft, 100, 100, 0, 0, 1.0});
    rig.core.pointer({GeoPointerUp, GeoButtonLeft, 100, 100, 0, 0, 1.05});
    REQUIRE(asked().size() == 2);
    CHECK(asked()[1].second.starts_with(
        R"({"selection": {"count": 1, "selected": [{"document": 0, "node": )"));
    CHECK(rig.host.detailShown);
    rig.host.time += 0.25;
    rig.core.frame();
    CHECK_FALSE(rig.host.detailShown);
    rig.core.answerHook("c4", asked()[1].first, card);
    CHECK(rig.host.detailShown);
    // Answered `default`, the viewer's; `{}`, none.
    rig.core.answerHook("c4", asked()[1].first, R"({"default": true})");
    CHECK_FALSE(rig.host.detailShown);
    rig.core.answerHook("c4", asked()[1].first, card);
    CHECK(rig.host.detailShown);
    rig.core.answerHook("c4", asked()[1].first, "{}");
    CHECK_FALSE(rig.host.detailShown);

    // No longer answered: the viewer's card, and nothing asked.
    rig.core.answerHook("c4", asked()[1].first, card);
    rig.core.setHooks(0);
    CHECK_FALSE(rig.host.detailShown);
    const usize asks = asked().size();
    rig.core.perform(GeoActionClearSelection);
    rig.core.frame();
    CHECK(asked().size() == asks);
    unlink(blob.c_str());
}

TEST_CASE("a drawing in a part's frame is drawn at each of its placements, or said not") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.setDrawing("c1", 1,
                        std::format(R"({{"id": "axes", "items": [
        {{"kind": "line", "points": [[2, 2, 0], [2, 2, 12]], "frame": {{"part": "#{}"}}}},
        {{"kind": "line", "points": [[0, 0, 0], [1, 0, 0]], "frame": {{"names": ["row", "nut"]}}}}]}})",
                                    bolt));
    const std::string report = rig.host.last(GeoEventDrawing);
    CHECK(report.starts_with(
        R"({"owner": "c1", "drawing": "axes", "items": 2, "drawn": 1, "problems": [{"item": 1, )"));
    REQUIRE(rig.core.frame().has_value());
    // One line, at each of the three bolts, each where its bolt is.
    REQUIRE(rig.renderer.marks.size() == 3);
    std::vector<double> xs;
    for (const MarkSegment& s : rig.renderer.marks) {
        CHECK(s.mark == 0);
        CHECK(s.b.z - s.a.z == doctest::Approx(12.0));
        xs.push_back(s.a.x);
    }
    std::sort(xs.begin(), xs.end());
    CHECK(xs[0] == doctest::Approx(2.0)); // the bolts are placed at 0, 20 and 40 along x
    CHECK(xs[1] == doctest::Approx(22.0));
    CHECK(xs[2] == doctest::Approx(42.0));
    unlink(blob.c_str());
}

TEST_CASE("dimensions' values are laid out for the view, and sent only while there are any") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    // Marks without values: nothing laid out, nothing sent.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [{"id": "line", "title": "Line", "shapes": [
          {"kind": "polyline", "points": [[0, 0, 0], [40, 0, 0]]}]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labelSyncs == 0);

    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [{"id": "width", "title": "Width", "shapes": [
          {"kind": "dimension", "from": [0, -4, 0], "to": [40, -4, 0], "text": "40.0"}]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labelSyncs == 1);
    REQUIRE(rig.renderer.labels.size() == 4);
    const std::vector<LabelGlyph> first = rig.renderer.labels;
    // Every glyph on the view.
    for (const LabelGlyph& glyph : first) {
        CHECK(glyph.origin.x > -20.0f);
        CHECK(glyph.origin.x < 800.0f);
        CHECK(glyph.origin.y > -40.0f);
        CHECK(glyph.origin.y < 600.0f);
    }

    // The same view again sends nothing; a snapshot of it neither.
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    rig.core.snapshot(false);
    CHECK(rig.renderer.labelSyncs == 1);

    // Another view sends them again, moved.
    rig.core.resize(1000, 600, 2.0f);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labelSyncs == 2);
    REQUIRE(rig.renderer.labels.size() == 4);
    CHECK(rig.renderer.labels[0].origin.x != first[0].origin.x);

    // Taken away, the renderer is told once, then nothing more.
    rig.core.clearAnnotations("row");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labelSyncs == 3);
    CHECK(rig.renderer.labels.empty());
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labelSyncs == 3);
    unlink(blob.c_str());
}

TEST_CASE("the detail card follows the focus, and the focused item is framed clear of it") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "plate", "title": "Plate", "label": "Plate", "body": "Too thin\nat the edge.",
            "emphasis": [{{"target": {{"names": ["row", "plate"]}}, "tone": "caution"}},
                         {{"target": {{"names": ["row", "lid"]}}, "tone": "note"}}]}},
          {{"id": "bolts", "title": "Bolts",
            "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "accent"}}]}}]}})",
                                        bolt));
    REQUIRE(rig.core.frame().has_value());

    // Until the app gives the card a width, nothing is laid out or announced.
    rig.core.focus("row", "plate");
    rig.core.focus("row", "");
    CHECK(rig.host.detailPublishes == 0);
    CHECK_FALSE(rig.host.saw(GeoEventDetailChanged));
    rig.core.setDetail(kit::kDetailWidth, {0, 0, 100, 0});
    CHECK(rig.host.detailPublishes == 0); // none, as before

    // A focus lays out its item's card: its tone, layer and place, title, body and what it tones,
    // a target that names nothing among them, with what it asked for.
    rig.core.focus("row", "plate");
    REQUIRE(rig.host.detailShown);
    CHECK(rig.host.saw(GeoEventDetailChanged));
    const auto has = [&](std::string_view text) {
        return std::find(rig.host.detailTexts.begin(), rig.host.detailTexts.end(), text) !=
               rig.host.detailTexts.end();
    };
    CHECK(has("1 OF 2"));
    CHECK(has("CAUTION \xC2\xB7 ROW"));
    CHECK(has("Plate"));
    CHECK(has("Too thin"));
    CHECK(has("at the edge."));
    CHECK(has("plate"));
    CHECK(has("row \xE2\x80\xBA lid: not found"));
    CHECK(rig.host.detailHeight > 100.0f);

    // Framed in the view the card leaves clear: the plate's pin stands in the middle of the 600
    // pixels left of the card's 100 points, not of the view's 800.
    rig.core.settleCamera();
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    const auto pin = std::find_if(rig.renderer.labels.begin(), rig.renderer.labels.end(),
                                  [](const LabelGlyph& g) { return g.cell >= kLabelShapeBase; });
    REQUIRE(pin != rig.renderer.labels.end());
    CHECK(pin->origin.x == doctest::Approx(300.0).epsilon(0.08));

    // The next item; a part placed three times; its placements stepped through.
    const u32 published = rig.host.detailPublishes;
    rig.core.focusStep(1);
    CHECK(rig.host.detailPublishes == published + 1);
    CHECK(has("2 OF 2"));
    CHECK(has("Bolts"));
    CHECK(has("bolt \xC3\x97 3"));
    rig.core.focusPlacement(1);
    CHECK(has("Placement 1 of 3"));

    // A style that colours the tones alike changes nothing; leaving the focus takes the card away.
    const u32 before = rig.host.detailPublishes;
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.host.detailPublishes == before);
    rig.core.focus("row", "");
    CHECK(rig.host.detailPublishes == before + 1);
    CHECK_FALSE(rig.host.detailShown);
    unlink(blob.c_str());
}

TEST_CASE("the detail card folds to its head as the app asks, and stays folded from item to item") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    rig.core.setAnnotations(std::format(R"({{"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {{"id": "plate", "title": "Plate", "label": "Plate", "body": "Too thin.",
            "emphasis": [{{"target": {{"names": ["row", "plate"]}}, "tone": "caution"}}]}},
          {{"id": "bolts", "title": "Bolts", "label": "Bolts", "body": "Three of them.",
            "emphasis": [{{"target": {{"part": "#{}"}}, "tone": "accent"}}]}}]}})",
                                        bolt));
    REQUIRE(rig.core.frame().has_value());
    rig.core.setDetail(kit::kDetailWidth, {0, 0, 100, 0});
    const auto has = [&](std::string_view text) {
        return std::find(rig.host.detailTexts.begin(), rig.host.detailTexts.end(), text) !=
               rig.host.detailTexts.end();
    };

    // Open, as at first; folded, its head alone, published again.
    rig.core.focus("row", "plate");
    REQUIRE(rig.host.detailShown);
    CHECK(has("Too thin."));
    const float whole = rig.host.detailHeight;
    u32 published = rig.host.detailPublishes;
    rig.core.setDetailFolded(true);
    CHECK(rig.host.detailPublishes == published + 1);
    CHECK(has("1 OF 2"));
    CHECK(has("Plate"));
    CHECK_FALSE(has("Too thin."));
    CHECK_FALSE(has("plate"));
    CHECK(rig.host.detailHeight < whole);

    // Folded still at the next item, and once the focus leaves and comes back; asking again for
    // what it is publishes nothing.
    rig.core.focusStep(1);
    CHECK(has("Bolts"));
    CHECK_FALSE(has("Three of them."));
    rig.core.focus("row", "");
    CHECK_FALSE(rig.host.detailShown);
    rig.core.focus("row", "plate");
    CHECK(has("Plate"));
    CHECK_FALSE(has("Too thin."));
    published = rig.host.detailPublishes;
    rig.core.setDetailFolded(true);
    CHECK(rig.host.detailPublishes == published);

    // What the app says the folded card covers frames the next item: none here, so the bolts'
    // pin stands in the middle of the whole 800 pixels.
    rig.core.setDetail(kit::kDetailWidth, {});
    rig.core.focusStep(1);
    rig.core.settleCamera();
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    const auto pin = std::find_if(rig.renderer.labels.begin(), rig.renderer.labels.end(),
                                  [](const LabelGlyph& g) { return g.cell >= kLabelShapeBase; });
    REQUIRE(pin != rig.renderer.labels.end());
    CHECK(pin->origin.x == doctest::Approx(400.0).epsilon(0.08));

    // Opened, all of it again.
    rig.core.setDetailFolded(false);
    CHECK(has("Three of them."));
    CHECK(rig.host.detailHeight > 100.0f);
    unlink(blob.c_str());
}

TEST_CASE("pins are laid out, a click on a pin or its label focuses, on a count comes nearer") {
    Rig rig;
    int bolt = 0;
    const std::string blob = test::importStepText(test::boltRowStep(bolt), GEO_TEST_WORKER_PATH);
    openBlob(rig, blob, "/models/row.step");
    rig.core.resize(800, 600, 2.0f);
    // The plate's pin at the middle of what it names, in the caution tone's shape.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [{"id": "plate", "title": "Plate", "label": "Plate",
          "emphasis": [{"target": {"names": ["row", "plate"]}, "tone": "caution"}]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.labelSyncs == 1);
    const auto shape = [&] {
        return std::find_if(rig.renderer.labels.begin(), rig.renderer.labels.end(),
                            [](const LabelGlyph& g) { return g.cell >= kLabelShapeBase; });
    };
    REQUIRE(shape() != rig.renderer.labels.end());
    CHECK(shape()->cell == u32(kLabelDiamond));
    const simd_float2 pin = shape()->origin;
    REQUIRE(rig.renderer.labels.size() == 1 + 5); // the pin, "Plate"

    const usize selections =
        std::count(rig.host.events.begin(), rig.host.events.end(), GeoEventSelectionChanged);
    const auto click = [&](simd_float2 at, double time) {
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, at.x, at.y, 0, 0, time});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, at.x, at.y, 0, 0, time + 0.05});
        REQUIRE(rig.core.frame().has_value());
    };
    // The pin focuses the plate, and pixels under it are no surface to select; its label, once
    // the view has framed the plate, leaves the focus.
    click(pin, 10.0);
    REQUIRE_FALSE(focusEvents(rig.host).empty());
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "plate"})");
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    const LabelGlyph& framed = rig.renderer.labels[3];
    click(framed.origin + simd_make_float2(10.0f, 25.0f) * framed.scale, 11.0);
    CHECK(focusEvents(rig.host).back().empty());
    CHECK(usize(std::count(rig.host.events.begin(), rig.host.events.end(),
                           GeoEventSelectionChanged)) == selections);

    // Pins of two items too close to tell apart become a count, a disc where a critical item's pin
    // is a triangle; a click on it brings the view nearer, until they stand apart, each with its
    // label, focusing nothing.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {"id": "a", "title": "A", "label": "A", "tone": "critical", "anchor": [20, 2, 6]},
          {"id": "b", "title": "B", "label": "B", "tone": "critical", "anchor": [20.5, 2, 6]}]})");
    REQUIRE(rig.core.frame().has_value());
    const auto disc = [&] {
        return std::find_if(rig.renderer.labels.begin(), rig.renderer.labels.end(),
                            [](const LabelGlyph& g) { return g.cell == kLabelCircle; });
    };
    const usize focuses = focusEvents(rig.host).size();
    int clicks = 0;
    for (; disc() != rig.renderer.labels.end() && clicks < 4; ++clicks) {
        click(disc()->origin, 12.0 + clicks);
        rig.core.requestFrame();
        REQUIRE(rig.core.frame().has_value());
    }
    CHECK(clicks >= 1);
    CHECK(clicks <= 3);
    CHECK(disc() == rig.renderer.labels.end());
    CHECK(std::count_if(rig.renderer.labels.begin(), rig.renderer.labels.end(),
                        [](const LabelGlyph& g) { return g.cell == u32(kLabelTriangle); }) == 2);
    CHECK(focusEvents(rig.host).size() == focuses);

    // Items on one spot stay a count however near the view comes: a click focuses the first.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "row",
        "title": "Row", "items": [
          {"id": "a", "title": "A", "label": "A", "tone": "critical", "anchor": [20, 2, 6]},
          {"id": "b", "title": "B", "label": "B", "tone": "critical", "anchor": [20, 2, 6]}]})");
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(disc() != rig.renderer.labels.end());
    click(disc()->origin, 20.0);
    CHECK(focusEvents(rig.host).back() == R"({"layer": "row", "item": "a"})");
    unlink(blob.c_str());
}

#endif

namespace {

// The messages of every event of a kind, in order.
std::vector<std::string> messagesOf(const FakeHost& host, GeoEventKind kind) {
    std::vector<std::string> out;
    for (usize i = 0; i < host.events.size(); ++i) {
        if (host.events[i] == kind) {
            out.push_back(host.messages[i]);
        }
    }
    return out;
}

// A number in an answer, as the first one after `key`.
double numberAfter(const std::string& json, const std::string& key) {
    const usize at = json.find("\"" + key + "\": ");
    REQUIRE_MESSAGE(at != std::string::npos, json);
    return std::strtod(json.c_str() + at + key.size() + 4, nullptr);
}

// The three numbers of a vector in an answer.
std::array<double, 3> vectorAfter(const std::string& json, const std::string& key) {
    const usize at = json.find("\"" + key + "\": [");
    REQUIRE_MESSAGE(at != std::string::npos, json);
    std::array<double, 3> v{};
    const char* p = json.c_str() + at + key.size() + 5;
    for (double& value : v) {
        char* end = nullptr;
        value = std::strtod(p, &end);
        p = end + 1;
    }
    return v;
}

} // namespace

TEST_CASE(
    "programs ask for the camera, what lies at a point, the selection, the files and the scene") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.core.setInsets({10, 20, 30, 40});
    rig.open();
    rig.host.answers.clear();

    // The camera, in millimetres, and the view and its clear area in points.
    rig.core.ask(1, GeoAskCamera, 0, 0);
    REQUIRE(rig.host.answers.size() == 1);
    CHECK(rig.host.answers[0].ask == 1);
    CHECK(rig.host.answers[0].question == GeoAskCamera);
    const std::string camera = rig.host.answers[0].json;
    CHECK(camera.find("\"projection\": \"orthographic\"") != std::string::npos);
    CHECK(numberAfter(camera, "width") == 400);
    CHECK(camera.find("\"clear\": {\"left\": 10, \"top\": 20, \"right\": 30, \"bottom\": 40}") !=
          std::string::npos);

    // Set as asked, the camera says so; an eye on its target is refused.
    GeoCamera set{};
    set.eye[0] = 5, set.eye[1] = -40, set.eye[2] = 3;
    set.target[0] = 5, set.target[1] = 0, set.target[2] = 3;
    set.up[2] = 1;
    set.height = 50;
    set.fields = GeoCameraEye | GeoCameraTarget | GeoCameraUp | GeoCameraHeight;
    rig.core.setCamera(set, false);
    rig.core.ask(2, GeoAskCamera, 0, 0);
    const std::string moved = rig.host.answers.back().json;
    CHECK(vectorAfter(moved, "eye") == std::array<double, 3>{5, -40, 3});
    CHECK(vectorAfter(moved, "target")[1] == doctest::Approx(0.0));
    CHECK(numberAfter(moved, "height") == doctest::Approx(50.0));
    GeoCamera same = set;
    same.target[1] = -40;
    rig.core.setCamera(same, false);
    rig.core.ask(3, GeoAskCamera, 0, 0);
    CHECK(rig.host.answers.back().json == moved);
    // Perspective alone keeps the target as large: the eye moves back along the view.
    GeoCamera perspective{};
    perspective.perspective = 1;
    perspective.fields = GeoCameraProjection;
    rig.core.setCamera(perspective, false);
    rig.core.ask(4, GeoAskCamera, 0, 0);
    CHECK(rig.host.answers.back().json.find("\"perspective\"") != std::string::npos);
    CHECK(numberAfter(rig.host.answers.back().json, "height") == doctest::Approx(50.0));

    // A box framed from a direction: looked at from there, in the middle of the clear area.
    const double from[3] = {0, 0, 1};
    rig.core.frameBox({simd_make_double3(20, 0, 0), simd_make_double3(21, 1, 1)},
                      simd_make_double3(from[0], from[1], from[2]), false);
    rig.core.ask(5, GeoAskCamera, 0, 0);
    const std::string framed = rig.host.answers.back().json;
    const std::array<double, 3> eye = vectorAfter(framed, "eye");
    const std::array<double, 3> target = vectorAfter(framed, "target");
    CHECK(eye[2] > target[2]);
    CHECK(eye[0] == doctest::Approx(target[0]));

    // What lies at a point: the part, its body and face, and where.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.ask(6, GeoAskPick, 100, 100);
    const std::string pick = rig.host.answers.back().json;
    CHECK(rig.host.answers.back().ask == 6);
    CHECK(pick.find("\"document\": 0, \"node\": 2, \"part\": 1, \"face\": 0, \"point\": [") == 1);
    // Off the view, nothing.
    rig.core.ask(7, GeoAskPick, -5, 100);
    CHECK(rig.host.answers.back().json == "{}");

    // Over nothing drawn, nothing, at once.
    rig.renderer.pixel.reset();
    rig.core.ask(12, GeoAskPick, 50, 60);
    CHECK(rig.host.answers.back().ask == 12);
    CHECK(rig.host.answers.back().json == "{}");
    CHECK_FALSE(rig.core.pendingPick().has_value());

    // A pick the renderer can't answer yet is held, a frame drawn for it, and answered once it can.
    rig.renderer.readable = false;
    const usize answered = rig.host.answers.size();
    rig.core.ask(8, GeoAskPick, 50, 60);
    CHECK(rig.host.answers.size() == answered);
    REQUIRE(rig.core.pendingPick().has_value());
    CHECK(*rig.core.pendingPick() == std::pair(100.0, 120.0));
    CHECK(rig.core.frame().has_value());
    CHECK(rig.host.answers.size() == answered);
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.renderer.readable = true;
    rig.core.pointerSettled();
    REQUIRE(rig.host.answers.size() == answered + 1);
    CHECK(rig.host.answers.back().ask == 8);
    CHECK_FALSE(rig.core.pendingPick().has_value());

    // Asked while a frame is owed, as after the camera is set, a pick answers from that frame,
    // not from the one before, which no longer shows what is there.
    while (rig.core.frame()) {
    }
    GeoCamera projection{};
    projection.fields = GeoCameraProjection;
    projection.perspective = 0;
    rig.core.setCamera(projection, false);
    rig.renderer.pixel.reset(); // what the frame before showed there
    rig.renderer.drawn = 0;
    rig.core.ask(13, GeoAskPick, 50, 60);
    REQUIRE(rig.core.pendingPick().has_value());
    const std::optional<engine::Frame> owed = rig.core.frame();
    REQUIRE(owed.has_value());
    CHECK(owed->view.serial > 0);
    CHECK(rig.core.pendingPick().has_value());
    rig.renderer.drawn = owed->view.serial;
    rig.renderer.pixel = render::PixelHit{1, 10.0}; // what it shows
    rig.core.pointerSettled();
    CHECK(rig.host.answers.back().ask == 13);
    CHECK(rig.host.answers.back().json.find("\"node\": 2") != std::string::npos);
    CHECK_FALSE(rig.core.pendingPick().has_value());
    rig.renderer.drawn = UINT64_MAX;

    // The selection: part A's two bodies, by their nodes; a face picked alone names its face.
    rig.core.selectNode(0, 1, false);
    rig.core.ask(9, GeoAskSelection, 0, 0);
    CHECK(rig.host.answers.back().json ==
          R"({"count": 2, "selected": [{"document": 0, "node": 2}, {"document": 0, "node": 3}]})");
    rig.core.ask(10, GeoAskSelection, 1, 0);
    CHECK(rig.host.answers.back().json ==
          R"({"count": 2, "selected": [{"document": 0, "node": 2}]})");
    rig.core.perform(GeoActionClearSelection);
    rig.core.setSelectionMode(GeoSelectFaces);
    rig.core.pointer({GeoPointerDown, GeoButtonLeft, 200, 200, 0, 0, 20.0});
    rig.core.pointer({GeoPointerUp, GeoButtonLeft, 200, 200, 0, 0, 20.05});
    rig.core.ask(11, GeoAskSelection, 0, 0);
    CHECK(rig.host.answers.back().json ==
          R"({"count": 1, "selected": [{"document": 0, "node": 2, "face": 0}]})");

    // The files open.
    rig.core.ask(12, GeoAskFiles, 0, 0);
    CHECK(rig.host.answers.back().json.starts_with(
        R"({"files": [{"document": 0, "name": "rig.step", "path": "/models/rig.step")"));

    // What is open, counted, and its box.
    rig.core.ask(13, GeoAskScene, 0, 0);
    const std::string scene = rig.host.answers.back().json;
    CHECK(rig.host.answers.back().ask == 13);
    CHECK(numberAfter(scene, "faces") == double(rig.core.sceneFaces()));
    CHECK(numberAfter(scene, "triangles") == double(rig.core.sceneTriangles()));
    const auto bounds = rig.core.sceneBounds();
    REQUIRE(bounds.has_value());
    CHECK(vectorAfter(scene, "min") ==
          std::array{double(bounds->min.x), double(bounds->min.y), double(bounds->min.z)});
    CHECK(vectorAfter(scene, "max") ==
          std::array{double(bounds->max.x), double(bounds->max.y), double(bounds->max.z)});
}

TEST_CASE("geometry queries: boxes, faces, meshes, distances and the normal under a point") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openTwoMeshes(); // two copies of a unit square in z = 0, made of two triangles
    const auto query = [&](u32 ask, std::string_view method, std::string_view params) {
        rig.core.query(ask, method, params);
        REQUIRE(!rig.host.answers.empty());
        CHECK(rig.host.answers.back().ask == ask);
        CHECK(rig.host.answers.back().question == GeoAskQuery);
        return rig.host.answers.back().json;
    };
    const auto code = [](const std::string& json) {
        json::Value value;
        std::string error;
        REQUIRE(json::parse(json, value, error));
        return value["error"]["code"].asNumber();
    };

    // A box from the points drawn, exact.
    std::string box = query(1, "scene.box", R"({"nodes": [0]})");
    CHECK(box.find("\"exact\": true") != std::string::npos);
    CHECK(vectorAfter(box, "min") == std::array{0.0, 0.0, 0.0});
    CHECK(vectorAfter(box, "max") == std::array{1.0, 1.0, 0.0});

    // Its faces: one, flat, its area 1 and its centre the middle.
    const std::string faces = query(2, "scene.faces", R"({"node": 0})");
    CHECK(numberAfter(faces, "area") == doctest::Approx(1.0));
    CHECK(vectorAfter(faces, "center") == std::array{0.5, 0.5, 0.0});
    CHECK(vectorAfter(faces, "normal")[2] == doctest::Approx(1.0));

    // Its mesh, placed, in JSON and base64.
    const std::string mesh = query(3, "scene.mesh", R"({"node": 0})");
    json::Value value;
    std::string error;
    REQUIRE(json::parse(mesh, value, error));
    CHECK(value["positions"].size() % 3 == 0);
    CHECK(value["triangles"].size() == 6);
    CHECK(value["faces"].size() == 2);
    CHECK(value["faceIds"].size() == 1);
    const std::string packed = query(4, "scene.mesh", R"({"node": 0, "encoding": "base64"})");
    REQUIRE(json::parse(packed, value, error));
    CHECK(value["encoding"].asString() == "base64");
    CHECK(value["triangles"].asString().size() == 4 * ((6 * 4 + 2) / 3));

    // The two copies touch: 0 apart, at a point they share.
    std::string distance =
        query(5, "scene.distance", R"({"a": {"names": []}, "b": {"document": 1, "names": []}})");
    CHECK(numberAfter(distance, "distance") == 0.0);

    // Errors: as the protocol numbers them.
    CHECK(code(query(6, "scene.box", R"({"nodes": [9]})")) == -32602);
    CHECK(code(query(7, "scene.box", R"({})")) == -32602);
    CHECK(code(query(8, "scene.what", R"({})")) == -32601);
    CHECK(code(query(9, "scene.faces", R"({"node": 0, "document": 5})")) == -32602);
    CHECK(code(query(10, "scene.distance",
                     R"({"a": {"names": ["nothing"]}, "b": {"names": []}})")) == -32602);
    CHECK(code(query(11, "scene.box", "[")) == -32602);

    // The normal under a point: a pick, with the surface's normal added.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    while (rig.core.frame()) {
    }
    const std::string at = query(12, "scene.at", R"({"x": 100, "y": 100})");
    CHECK(at.find("\"face\": 0") != std::string::npos);
    CHECK(std::abs(vectorAfter(at, "normal")[2]) == doctest::Approx(1.0));
    rig.renderer.pixel.reset();
    CHECK(query(13, "scene.at", R"({"x": 100, "y": 100})") == "{}");
    CHECK(code(query(14, "scene.at", R"({"x": 100})")) == -32602);

    // With nothing open, no model.
    rig.core.close();
    CHECK(code(query(15, "scene.box", R"({"nodes": [0]})")) == -32004);
}

TEST_CASE("geometry queries before a body's geometry arrives: a loose box, and not yet") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open(); // a model with no geometry
    rig.core.query(1, "scene.box", R"({"nodes": [2]})");
    const std::string box = rig.host.answers.back().json;
    CHECK(box.find("\"exact\": false") != std::string::npos);
    rig.core.query(2, "scene.faces", R"({"node": 2})");
    CHECK(rig.host.answers.back().json.find("\"code\": -32005") != std::string::npos);
    // A part of two bodies is not one body to measure.
    rig.core.query(3, "scene.faces", R"({"node": 1})");
    CHECK(rig.host.answers.back().json.find("\"code\": -32602") != std::string::npos);
}

TEST_CASE("reports cost nothing until asked for: the camera once a frame it moves, and clicks") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    const auto drawAll = [&] {
        for (int i = 0; i < 4 && rig.core.frame().has_value(); ++i) {
        }
    };
    drawAll();
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    const auto click = [&](double at) {
        rig.core.pointer({GeoPointerDown, GeoButtonLeft, 200, 200, 0, 0, at});
        rig.core.pointer({GeoPointerUp, GeoButtonLeft, 200, 200, 0, 0, at + 0.05});
    };
    // Not asked for: none made, whatever moves or is clicked.
    rig.core.perform(GeoActionViewTop);
    drawAll();
    click(30.0);
    CHECK(messagesOf(rig.host, GeoEventCameraMoved).empty());
    CHECK(messagesOf(rig.host, GeoEventPicked).empty());

    // Asked for: the camera as it is, on the next frame drawn, and again only once it moves.
    rig.core.setReports(GeoReportCamera | GeoReportPicks);
    rig.core.requestFrame();
    drawAll();
    REQUIRE(messagesOf(rig.host, GeoEventCameraMoved).size() == 1);
    rig.core.requestFrame();
    drawAll();
    CHECK(messagesOf(rig.host, GeoEventCameraMoved).size() == 1);
    rig.core.perform(GeoActionViewFront);
    drawAll();
    CHECK(messagesOf(rig.host, GeoEventCameraMoved).size() == 2);

    // A click: what was clicked, before the selection it makes.
    const usize before = rig.host.events.size();
    click(40.0);
    const std::vector<GeoEventKind> after(rig.host.events.begin() + std::ptrdiff_t(before),
                                          rig.host.events.end());
    const auto picked = std::find(after.begin(), after.end(), GeoEventPicked);
    REQUIRE(picked != after.end());
    CHECK(std::find(after.begin(), after.end(), GeoEventSelectionChanged) > picked);
    CHECK(messagesOf(rig.host, GeoEventPicked).back().find("\"part\": 1") != std::string::npos);

    // Asked no more: none again.
    rig.core.setReports(0);
    rig.core.perform(GeoActionViewTop);
    drawAll();
    click(50.0);
    CHECK(messagesOf(rig.host, GeoEventCameraMoved).size() == 2);
    CHECK(messagesOf(rig.host, GeoEventPicked).size() == 1);
}

TEST_CASE("the pointer and keys nothing took, said while programs hear them, a move once a frame") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    while (rig.core.frame()) {
    }
    const auto said = [&](GeoEventKind kind) {
        std::vector<std::string> out;
        for (usize e = 0; e < rig.host.events.size(); ++e) {
            if (rig.host.events[e] == kind) {
                out.push_back(rig.host.messages[e]);
            }
        }
        return out;
    };
    const auto at = [&](GeoPointerKind kind, GeoPointerButton button, float x, float y,
                        u32 modifiers) {
        rig.core.pointer({kind, button, x, y, 0, modifiers, 1.0});
    };
    // Not heard, nothing is said.
    at(GeoPointerMove, GeoButtonNone, 100, 100, 0);
    rig.core.frame();
    CHECK(said(GeoEventPointer).empty());
    CHECK_FALSE(rig.core.programKey("k"));
    CHECK(said(GeoEventKey).empty());

    rig.core.setReports(GeoReportPointer | GeoReportKeys);
    // A press, at once, in points, with what hover found there.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    at(GeoPointerMove, GeoButtonNone, 400, 300, 0);
    rig.core.frame();
    REQUIRE(said(GeoEventPointer).size() == 1);
    CHECK(said(GeoEventPointer)[0].starts_with(
        R"({"kind": "move", "x": 200, "y": 150, "buttons": [], "modifiers": [], "under": {"document": 0)"));
    at(GeoPointerDown, GeoButtonLeft, 400, 300, nav::kModifierShift);
    REQUIRE(said(GeoEventPointer).size() == 2);
    CHECK(said(GeoEventPointer)[1].starts_with(
        R"({"kind": "down", "x": 200, "y": 150, "button": "left", "buttons": ["left"], "modifiers": ["shift"], "under": {"document": 0)"));
    // Moves, however many, are said once a frame, the last.
    at(GeoPointerMove, GeoButtonNone, 402, 300, nav::kModifierShift);
    at(GeoPointerMove, GeoButtonNone, 404, 301, nav::kModifierShift);
    CHECK(said(GeoEventPointer).size() == 2);
    rig.core.frame();
    REQUIRE(said(GeoEventPointer).size() == 3);
    CHECK(said(GeoEventPointer)[2].starts_with(
        R"({"kind": "move", "x": 202, "y": 150.5, "buttons": ["left"], "modifiers": ["shift"])"));
    rig.core.frame();
    CHECK(said(GeoEventPointer).size() == 3);
    at(GeoPointerUp, GeoButtonLeft, 404, 301, 0);
    REQUIRE(said(GeoEventPointer).size() == 4);
    CHECK(said(GeoEventPointer)[3].starts_with(
        R"({"kind": "up", "x": 202, "y": 150.5, "button": "left", "buttons": [], "modifiers": [])"));
    rig.renderer.pixel.reset();

    // A key no command has is said; one a command has is its command's alone.
    rig.core.setPrograms(R"([{"client": 2, "name": "glint",
        "commands": [{"id": "next", "title": "Next", "key": "n"}]}])");
    CHECK_FALSE(rig.core.programKey("shift+k"));
    REQUIRE(said(GeoEventKey).size() == 1);
    CHECK(said(GeoEventKey)[0] == R"({"key": "k", "modifiers": ["shift"]})");
    CHECK(rig.core.programKey("n"));
    CHECK(said(GeoEventKey).size() == 1);
    rig.core.setReports(0);
    CHECK_FALSE(rig.core.programKey("k"));
    CHECK(said(GeoEventKey).size() == 1);
}

TEST_CASE("programs' commands and panels are chrome: published, used and keyed, with no frame") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    while (rig.core.frame()) {
    }
    rig.core.setTakenKeys("f h shift+f");
    rig.core.setPrograms(R"([{"client": 2, "name": "glint",
        "commands": [{"id": "next", "title": "Next", "key": "n"}, {"id": "fit", "title": "Fit", "key": "F"}],
        "panels": [{"id": "p", "rows": [{"kind": "toggle", "id": "thin", "label": "Thin", "on": false}]}]}])");
    CHECK(
        rig.host.last(GeoEventPrograms) ==
        R"({"programs": [{"client": 2, "commands": [{"id": "next", "key": "n"}, {"id": "fit", "refused": "GeometryView uses this key"}], "problems": []}]})");
    // Nothing laid out until the view has a width; then once, and again only when it changes.
    CHECK(rig.host.programsPublishes == 0);
    rig.core.setProgramsWidth(annotate::kProgramsWidth);
    CHECK(rig.host.programsPublishes == 1);
    CHECK(rig.host.saw(GeoEventProgramsChanged));
    CHECK(rig.host.programsHeight > 0.0f);
    rig.core.setProgramsWidth(annotate::kProgramsWidth);
    CHECK(rig.host.programsPublishes == 2); // a width given again lays it out again

    // The toggle, used: its program is told, and the view shows it flipped.
    u32 toggle = 0;
    for (const GeoGalleryItem& item : rig.host.programsItems) {
        if (item.target_kind == GeoTargetProgram) {
            toggle = item.target; // the last control: the toggle
        }
    }
    rig.core.useProgram(toggle);
    CHECK(rig.host.last(GeoEventProgramCommand) ==
          R"({"client": 2, "command": "thin", "panel": "p", "value": true})");
    CHECK(rig.host.programsPublishes == 3);
    CHECK(rig.core.programKey("N"));
    CHECK(rig.host.last(GeoEventProgramCommand) == R"({"client": 2, "command": "next"})");
    CHECK_FALSE(rig.core.programKey("f"));

    // None of it draws a frame.
    CHECK_FALSE(rig.core.frame().has_value());

    // Declarations that can't be read are refused whole; none, and the view is emptied.
    rig.core.setPrograms("{");
    CHECK(rig.host.last(GeoEventPrograms).starts_with(R"({"error": )"));
    rig.core.setPrograms("[]");
    CHECK(rig.host.programsItems.empty());
    CHECK(rig.host.programsPublishes == 4);
    CHECK_FALSE(rig.core.frame().has_value());
}

namespace {

// The answer a renderer gives a triangle query: a triangle around the query's point, square to its
// line, so the pointer stays over it while it moves a little.
TriangleAnswer answerAround(const TriangleQuery& query, u32 triangle) {
    const simd_float3 p = query.origin.xyz, d = query.direction.xyz;
    const simd_float3 side = simd_normalize(simd_cross(
        d, std::abs(d.z) < 0.9f ? simd_make_float3(0, 0, 1) : simd_make_float3(1, 0, 0)));
    const simd_float3 up = simd_cross(d, side);
    TriangleAnswer answer{};
    answer.best = 0;
    answer.winner = triangle;
    answer.serial = query.serial;
    answer.found = 1;
    const auto at = [](simd_float3 q) { return simd_make_float4(q.x, q.y, q.z, 0.0f); };
    answer.mark.a = at(p - 1000.0f * side - 1000.0f * up);
    answer.mark.b = at(p + 1000.0f * side - 1000.0f * up);
    answer.mark.c = at(p + 2000.0f * up);
    answer.mark.occurrence = query.occurrence;
    answer.mark.flags = kTriangleMarkHovered;
    return answer;
}

GeoPointerEvent pointerAt(GeoPointerKind kind, float x, float y, double time, u32 modifiers = 0) {
    return {kind, GeoButtonLeft, x, y, 0, modifiers, time};
}

} // namespace

TEST_CASE("triangle mode is offered only while a mesh file is open, and ends when it closes") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    CHECK_FALSE(rig.host.summary.selection.meshes);
    rig.core.setSelectionMode(GeoSelectTriangles);
    CHECK(rig.host.summary.selection.mode == GeoSelectFaces);

    rig.openMesh(true);
    CHECK(rig.host.summary.selection.meshes);
    rig.core.setSelectionMode(GeoSelectTriangles);
    CHECK(rig.host.summary.selection.mode == GeoSelectTriangles);

    rig.core.close();
    rig.core.frame();
    CHECK(rig.host.summary.selection.mode == GeoSelectFaces);
    CHECK_FALSE(rig.host.summary.selection.meshes);
}

TEST_CASE("in triangle mode, the triangle under the pointer is asked of the renderer, once") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openMesh();
    rig.core.frame();
    rig.core.setSelectionMode(GeoSelectTriangles);
    rig.renderer.pixel = render::PixelHit{1, 10.0};

    rig.core.pointer(pointerAt(GeoPointerMove, 400, 300, 1.0));
    rig.core.frame(); // hover is checked as each frame is made
    REQUIRE(rig.renderer.triangleQueries.size() == 1);
    const TriangleQuery query = rig.renderer.triangleQueries.back();
    CHECK(query.face == 0);
    CHECK(query.meshletCount > 0);
    CHECK(rig.renderer.triangleHovered); // the GPU draws what it finds, before it is read back
    CHECK_FALSE(rig.core.hoveredTriangle().has_value());

    // Until the answer comes back, frames keep coming; then the triangle is known.
    CHECK(rig.core.frame().has_value());
    rig.renderer.answer = answerAround(query, 7);
    rig.core.frame();
    REQUIRE(rig.core.hoveredTriangle().has_value());
    CHECK(rig.core.hoveredTriangle()->ref.triangle == 7);
    CHECK(rig.host.saw(GeoEventTrianglesChanged));

    // Moving over the same triangle asks nothing more.
    rig.core.pointer(pointerAt(GeoPointerMove, 402, 301, 1.1));
    rig.core.frame();
    CHECK(rig.renderer.triangleQueries.size() == 1);

    // Off the model: nothing hovered, nothing drawn as hovered.
    rig.renderer.pixel.reset();
    rig.core.pointer(pointerAt(GeoPointerMove, 10, 10, 1.2));
    rig.core.frame();
    CHECK_FALSE(rig.core.hoveredTriangle().has_value());
    CHECK_FALSE(rig.renderer.triangleHovered);
    // Face hover lights nothing up in this mode.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.pointer(pointerAt(GeoPointerMove, 400, 300, 1.3));
    rig.core.frame();
    CHECK(rig.core.hoveredId() == 1);
    CHECK(rig.renderer.triangleQueries.size() == 2);
}

TEST_CASE("clicking selects the triangle found, shift adds or takes away, and empty clears") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openMesh();
    rig.core.frame();
    rig.core.setSelectionMode(GeoSelectTriangles);
    rig.renderer.pixel = render::PixelHit{1, 10.0};

    // A click before any hover: held until its answer comes, then selected.
    rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, 1.0));
    rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, 1.05));
    REQUIRE_FALSE(rig.renderer.triangleQueries.empty());
    CHECK(rig.core.selectedTriangles().empty());
    rig.renderer.answer = answerAround(rig.renderer.triangleQueries.back(), 3);
    rig.core.frame();
    REQUIRE(rig.core.selectedTriangles().size() == 1);
    CHECK(rig.core.selectedTriangles().all()[0].ref.triangle == 3);
    CHECK(rig.renderer.triangleMarks.size() == 1);
    CHECK(rig.host.summary.selection.triangles == 1);

    // Clicking it again with shift takes it away, at once: it is still under the pointer.
    const usize asked = rig.renderer.triangleQueries.size();
    rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, 2.0, nav::kModifierShift));
    rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, 2.05, nav::kModifierShift));
    CHECK(rig.renderer.triangleQueries.size() == asked);
    CHECK(rig.core.selectedTriangles().empty());
    CHECK(rig.renderer.triangleMarks.empty());

    // Selected again, then a click on nothing clears it.
    rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, 3.0));
    rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, 3.05));
    CHECK(rig.core.selectedTriangles().size() == 1);
    rig.renderer.pixel.reset();
    rig.core.pointer(pointerAt(GeoPointerDown, 20, 20, 4.0));
    rig.core.pointer(pointerAt(GeoPointerUp, 20, 20, 4.05));
    CHECK(rig.core.selectedTriangles().empty());

    // Switching to faces clears what triangle mode selected and drew.
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, 5.0));
    rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, 5.05));
    CHECK(rig.core.selectedTriangles().size() == 1);
    rig.core.setSelectionMode(GeoSelectFaces);
    CHECK(rig.core.selectedTriangles().empty());
    CHECK(rig.renderer.triangleMarks.empty());
    CHECK_FALSE(rig.renderer.triangleHovered);
}

namespace {
// Three corners as a binary STL file writes them, packed.
std::array<u8, 36> packed(const std::array<simd_float3, 3>& corners) {
    std::array<u8, 36> out{};
    for (usize k = 0; k < 3; ++k) {
        const std::array<float, 3> c = {corners[k].x, corners[k].y, corners[k].z};
        std::memcpy(out.data() + k * 12, c.data(), 12);
    }
    return out;
}
} // namespace

TEST_CASE("a triangle found knows its number in its file, and a selected one its file's corners") {
    // Its number, as the cache file has it: the GPU names triangles in the order they are drawn.
    const std::vector<std::shared_ptr<scene::Segment>> segments = meshSegments();
    const format::SegmentView& view = segments.back()->view();
    REQUIRE(view.definitions.size() == 1);
    REQUIRE(view.triangleSources.size() == 2);
    const u32 first = view.definitions[0].firstTriangle;
    const u32 expected = view.triangleSources[first + 1];

    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openMesh();
    rig.core.frame();
    rig.core.setSelectionMode(GeoSelectTriangles);
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.pointer(pointerAt(GeoPointerMove, 400, 300, 1.0));
    rig.core.frame();
    REQUIRE(rig.renderer.triangleQueries.size() == 1);
    const TriangleAnswer answer = answerAround(rig.renderer.triangleQueries.back(), 1);
    rig.renderer.answer = answer;
    rig.core.frame();
    REQUIRE(rig.core.hoveredTriangle().has_value());
    CHECK(rig.core.hoveredTriangle()->number == expected); // mapped: nothing read for it
    CHECK(rig.host.byteReads.empty());                     // hovered: nor its corners

    // Selected: its corners are read from the file, the binary STL record for its number.
    rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, 2.0));
    rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, 2.05));
    REQUIRE(rig.core.selectedTriangles().size() == 1);
    REQUIRE(rig.host.byteReads.size() == 1);
    const FakeHost::ByteRead read = rig.host.byteReads[0];
    CHECK(read.source);
    CHECK(read.path == "/models/mesh.stl");
    CHECK(read.offset == 84 + 50 * u64(expected) + 12);
    CHECK(read.length == 36);
    CHECK_FALSE(rig.core.selectedTriangles().all()[0].exact.has_value());

    // The file's corners, in its own order and a little off the grid drawn: they are shown.
    const std::array<simd_float3, 3> file = {answer.mark.c.xyz + 1e-4f, answer.mark.a.xyz,
                                             answer.mark.b.xyz};
    const std::array<u8, 36> bytes = packed(file);
    const usize events = rig.host.events.size();
    rig.core.bytesRead(read.read, std::span<const u8>(bytes));
    const model::PickedTriangle& picked = rig.core.selectedTriangles().all()[0];
    REQUIRE(picked.exact.has_value());
    CHECK((*picked.exact)[0].x == file[0].x);
    CHECK((*picked.exact)[0].y == file[0].y);
    CHECK((*picked.exact)[0].z == file[0].z);
    CHECK(rig.host.saw(GeoEventTrianglesChanged));
    CHECK(rig.host.events.size() > events);
    // The hovered one is the same triangle, and knows as much.
    REQUIRE(rig.core.hoveredTriangle().has_value());
    CHECK(rig.core.hoveredTriangle()->exact.has_value());

    // Asked once: a later answer for the same triangle reads nothing again.
    rig.core.bytesRead(read.read, std::span<const u8>(bytes));
    CHECK(rig.host.byteReads.size() == 1);
}

TEST_CASE("a selected triangle's corners that are not the ones drawn are not shown as the file's") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openMesh();
    rig.core.frame();
    rig.core.setSelectionMode(GeoSelectTriangles);
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, 1.0));
    rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, 1.05));
    REQUIRE_FALSE(rig.renderer.triangleQueries.empty());
    const TriangleAnswer answer = answerAround(rig.renderer.triangleQueries.back(), 0);
    rig.renderer.answer = answer;
    rig.core.frame();
    REQUIRE(rig.core.selectedTriangles().size() == 1);
    REQUIRE(rig.host.byteReads.size() == 1);

    // An ASCII file, or one changed since: other numbers there.
    const std::array<simd_float3, 3> file = {answer.mark.a.xyz, answer.mark.b.xyz,
                                             answer.mark.c.xyz + 5.0f};
    const std::array<u8, 36> bytes = packed(file);
    rig.core.bytesRead(rig.host.byteReads[0].read, std::span<const u8>(bytes));
    CHECK_FALSE(rig.core.selectedTriangles().all()[0].exact.has_value());

    // A read that failed shows the corners as drawn too, and is not asked again.
    rig.core.bytesRead(rig.host.byteReads[0].read, std::nullopt);
    CHECK_FALSE(rig.core.selectedTriangles().all()[0].exact.has_value());
    CHECK(rig.host.byteReads.size() == 1);
}

TEST_CASE("closing the files tells the app nothing is under the pointer, once") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.open();
    rig.core.frame();
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    rig.core.pointer(pointerAt(GeoPointerMove, 400, 300, 1.0));
    rig.core.frame();
    const auto hovers = [&] {
        return std::count(rig.host.events.begin(), rig.host.events.end(), GeoEventHoverChanged);
    };
    REQUIRE(hovers() == 1);
    // Its label would name a part of a file no longer open, and the app's tree has none.
    rig.core.close();
    CHECK(hovers() == 2);
    rig.renderer.pixel.reset();
    rig.core.frame();
    CHECK(hovers() == 2);
}

TEST_CASE("a triangle selected while another's corners are read has its own read once that ends") {
    Rig rig;
    rig.core.resize(800, 600, 2.0f);
    rig.openMesh();
    rig.core.frame();
    rig.core.setSelectionMode(GeoSelectTriangles);
    rig.renderer.pixel = render::PixelHit{1, 10.0};
    const auto click = [&](u32 triangle, double time) {
        rig.core.pointer(pointerAt(GeoPointerDown, 400, 300, time));
        rig.core.pointer(pointerAt(GeoPointerUp, 400, 300, time + 0.05));
        rig.renderer.answer = answerAround(rig.renderer.triangleQueries.back(), triangle);
        rig.core.frame();
    };
    click(0, 1.0);
    REQUIRE(rig.host.byteReads.size() == 1);
    // Another, in its place, while the first's corners are on their way: it waits.
    rig.renderer.pixel = render::PixelHit{1, 9.0};
    rig.core.pointer(pointerAt(GeoPointerMove, 300, 200, 1.5));
    rig.core.frame();
    click(1, 2.0);
    REQUIRE(rig.core.selectedTriangles().size() == 1);
    REQUIRE(rig.core.selectedTriangles().all()[0].ref.triangle == 1);
    CHECK(rig.host.byteReads.size() == 1);
    // The first's answer, for a triangle no longer selected: the second's read follows.
    rig.core.bytesRead(rig.host.byteReads[0].read, std::nullopt);
    REQUIRE(rig.host.byteReads.size() == 2);
    CHECK(rig.host.byteReads[1].offset != rig.host.byteReads[0].offset);
}

TEST_CASE("a drawing's mesh outlined in its own look: found again as the eye moves, only then") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    rig.openMesh();
    REQUIRE(rig.core.frame().has_value());
    // Looking along -x at the side of a tube about z, 32 facets round, radius 10.
    const auto look = [&](double x, double y) {
        GeoCamera camera{};
        camera.eye[0] = x, camera.eye[1] = y, camera.eye[2] = 5;
        camera.target[2] = 5;
        camera.up[2] = 1;
        camera.fields = GeoCameraEye | GeoCameraTarget | GeoCameraUp;
        rig.core.setCamera(camera, false);
    };
    look(60, 0);
    std::string positions, triangles;
    for (int k = 0; k < 32; ++k) {
        const double a = 2.0 * std::numbers::pi * k / 32;
        positions +=
            std::format("{}{}, {}, 0, {}, {}, 10", positions.empty() ? "" : ", ", 10 * std::cos(a),
                        10 * std::sin(a), 10 * std::cos(a), 10 * std::sin(a));
        const int i = 2 * k, j = 2 * ((k + 1) % 32);
        triangles += std::format("{}{}, {}, {}, {}, {}, {}", triangles.empty() ? "" : ", ", i, j,
                                 j + 1, i, j + 1, i + 1);
    }
    rig.core.setDrawing("c1", 1,
                        std::format(R"({{"id": "d", "items": [{{"kind": "mesh",
        "positions": [{}], "triangles": [{}], "opacity": 0.35, "cap": false,
        "edges": {{"pattern": "phantom"}}}}]}})",
                                    positions, triangles));
    REQUIRE(rig.core.frame().has_value());
    // The pattern, then a line down each side, at y = ±10.
    const auto sides = [&](int across) {
        REQUIRE(rig.renderer.outlines.size() == 3);
        for (usize k = 1; k < 3; ++k) {
            const MarkSegment& s = rig.renderer.outlines[k];
            CHECK(std::abs(std::abs(across == 1 ? s.a.y : s.a.x) - 10.0f) < 1e-3f);
            CHECK(std::abs(s.a.z - s.b.z) == doctest::Approx(10.0f));
        }
    };
    CHECK(rig.renderer.outlineSyncs == 1);
    sides(1);
    // Its mesh drawn as its look says: no cap, no edges of the style's, no outline of its own.
    const u32 flags = kStateOpen | kStateNoEdges | kStateNoOutline;
    REQUIRE_FALSE(rig.host.meshes.empty());
    packFor(rig, rig.host.meshes.back().first, rig.host.meshes.back().second);
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.renderer.words.size() == 2);
    CHECK((rig.renderer.words[1].flags & flags) == flags);
    // The same eye: not found again, unless the marks are made again, as the packed mesh makes
    // them.
    const u32 syncs = rig.renderer.outlineSyncs;
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.outlineSyncs == syncs);
    // Another: found again, along its other sides.
    look(0, -60);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.outlineSyncs == syncs + 1);
    sides(0);
    // Gone with its drawing.
    rig.core.clearDrawings("c1", "");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.outlineSyncs == syncs + 2);
    CHECK(rig.renderer.outlines.empty());
}

TEST_CASE("a drawing's meshes are packed with a layer's, in their own looks, none of its focus") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    rig.openMesh();
    REQUIRE(rig.core.frame().has_value());
    rig.core.setAnnotations(meshLayer("m", 5.0));
    rig.core.setDrawing("c1", 1, R"({"id": "sim", "items": [
        {"kind": "mesh", "positions": [0, 0, 0, 2, 0, 0, 0, 2, 0], "triangles": [0, 1, 2],
         "colour": "#00ff00", "opacity": 0.5},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0], "triangles": [0, 1, 2]},
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 3]},
        {"kind": "mesh", "anchor": "view", "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0],
         "triangles": [0, 1, 2]},
        {"kind": "mesh", "positions": [0, 0, 5, 1, 0, 5, 0, 1, 5], "triangles": [0, 1, 2],
         "tone": "accent"}]})");
    const auto report = [&] {
        for (usize e = rig.host.events.size(); e-- > 0;) {
            if (rig.host.events[e] == GeoEventDrawing) {
                return rig.host.messages[e];
            }
        }
        return std::string();
    };
    CHECK(report() ==
          R"({"owner": "c1", "drawing": "sim", "items": 5, "drawn": 2, "skipped": [)"
          R"("Item 1: a mesh has three positions or more, and three indices a triangle.", )"
          R"("Item 2: a triangle's index is past its positions.", )"
          R"("Item 3: a mesh is drawn in the model, not on the view."]})");
    REQUIRE(rig.core.frame().has_value());
    // One request, the layer's mesh, then the drawing's two.
    REQUIRE_FALSE(rig.host.meshes.empty());
    const auto [token, request] = rig.host.meshes.back();
    format::MeshRequest asked;
    std::string error;
    REQUIRE_MESSAGE(format::readMeshRequest(request, asked, error), error);
    CHECK(asked.meshes.size() == 3);
    packFor(rig, token, request);
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.renderer.looks.size() == 4);
    const auto drawnShown = [&] {
        // Its colour, half as opaque, a ghost for the ghosts' pass, so clicks pass through it
        // (protocol-2.md, "A mesh"); the other in its tone.
        const u32 green = rig.renderer.looks[2] & kLookIndex;
        REQUIRE(green * 3 < rig.renderer.paletteWords.size());
        const std::array<u32, 3> own =
            render::ownTexels(render::styleNamed(render::StyleName::Illustration), 0x00FF00u);
        CHECK(rig.renderer.paletteWords[green * 3] == ((own[0] & 0x00FFFFFFu) | 128u << 24));
        CHECK((rig.renderer.words[2].flags & (kStateGhost | kStateFaded)) == kStateGhost);
        CHECK(rig.renderer.looks[3] ==
              rig.renderer.toneLooks + annotate::toneCode(annotate::Tone::Accent) - 1);
        CHECK(rig.renderer.words[3].flags == 0);
    };
    CHECK(rig.renderer.looks[1] == rig.renderer.toneLooks + u32(annotate::Tone::Critical));
    drawnShown();

    // Hovered or picked, a drawn mesh is its owner's: the second, the drawing's item 4.
    REQUIRE(rig.renderer.annotationBases.size() == 3);
    rig.renderer.pixel = render::PixelHit{rig.renderer.annotationBases[2], 10.0};
    rig.core.pointer({GeoPointerMove, GeoButtonLeft, 20, 20, 0, 0, 1.0});
    rig.core.requestFrame();
    REQUIRE(rig.core.frame().has_value());
    CHECK(messagesOf(rig.host, GeoEventHoverChanged).back() ==
          R"({"owner": "c1", "drawing": "sim", "item": 4})");
    rig.core.ask(21, GeoAskPick, 20, 20);
    CHECK(rig.host.answers.back().json == R"({"owner": "c1", "drawing": "sim", "item": 4})");
    rig.core.pointer({GeoPointerDown, GeoButtonLeft, 20, 20, 0, 0, 2.0});
    rig.core.pointer({GeoPointerUp, GeoButtonLeft, 20, 20, 0, 0, 2.05});
    CHECK(messagesOf(rig.host, GeoEventFocusChanged).empty());
    rig.renderer.pixel.reset();

    // Another item of the layer focused, in glass, then quiet: the layer's mesh takes the context,
    // the drawing's are as they were.
    rig.core.focus("m", "spot");
    rig.core.setFocusContext(GeoFocusGlass);
    REQUIRE(rig.core.frame().has_value());
    CHECK((rig.renderer.words[1].flags & kStateGhost) != 0);
    drawnShown();
    rig.core.setFocusContext(GeoFocusQuiet);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.looks[1] == rig.renderer.toneLooks + annotate::kToneCount);
    drawnShown();
    rig.core.focus("m", "");

    // Cleared, the layer's mesh alone is packed again.
    rig.core.clearDrawings("c1", "");
    REQUIRE(rig.core.frame().has_value());
    const auto [again, alone] = rig.host.meshes.back();
    REQUIRE_MESSAGE(format::readMeshRequest(alone, asked, error), error);
    CHECK(asked.meshes.size() == 1);
}

TEST_CASE("a drawing's mesh is coloured by its field: its values at its packed vertices") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    rig.openMesh();
    REQUIRE(rig.core.frame().has_value());
    // Two triangles, four points; the values run 0 to 30 over a range of 0 to 30.
    rig.core.setDrawing("c1", 1, R"({"id": "sim", "items": [
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0],
         "triangles": [0, 1, 2, 0, 2, 3], "field": {"values": [0, 10, 20, 30], "map": "grey"}}]})");
    REQUIRE(rig.core.frame().has_value());
    REQUIRE_FALSE(rig.host.meshes.empty());
    const auto [token, request] = rig.host.meshes.back();
    packFor(rig, token, request);
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.renderer.words.size() == 2);
    CHECK((rig.renderer.words[1].flags & kStateField) != 0);
    CHECK((rig.renderer.words[0].flags & kStateField) == 0);
    // Its look's second texel is where its values start, its third where its map's colours do.
    const u32 look = rig.renderer.looks[1] & kLookIndex;
    const std::vector<u32>& palette = rig.renderer.paletteWords;
    REQUIRE(look * 3 + 2 < palette.size());
    const u32 base = palette[look * 3 + 1], row = palette[look * 3 + 2];
    REQUIRE(row + render::kColourMapEntries <= palette.size());
    CHECK(palette[row] == 0xFF000000u);
    CHECK(palette[row + 255] == 0xFFFFFFFFu);
    // Four packed vertices or more, each one of the four values along the range.
    REQUIRE(base < palette.size());
    std::set<float> along;
    for (u32 v = base; v < palette.size(); ++v) {
        along.insert(std::bit_cast<float>(palette[v]));
    }
    CHECK(along == std::set<float>{0.0f, 1.0f / 3.0f, 2.0f / 3.0f, 1.0f});

    // Drawn again with other values, the same mesh: nothing is packed again; the values change.
    const usize packs = rig.host.meshes.size();
    rig.core.setDrawing("c1", 2, R"({"id": "sim", "items": [
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0],
         "triangles": [0, 1, 2, 0, 2, 3], "field": {"values": [30, 30, 30, 30],
         "range": [0, 60]}}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.host.meshes.size() == packs);
    const u32 again = rig.renderer.looks[1] & kLookIndex;
    const u32 at = rig.renderer.paletteWords[again * 3 + 1];
    CHECK(std::bit_cast<float>(rig.renderer.paletteWords[at]) == 0.5f);
    CHECK((rig.renderer.words[1].flags & kStateField) != 0);

    // Without a field, it is its tone's again, and carries no field.
    rig.core.setDrawing("c1", 3, R"({"id": "sim", "items": [
        {"kind": "mesh", "positions": [0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0],
         "triangles": [0, 1, 2, 0, 2, 3]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK((rig.renderer.words[1].flags & kStateField) == 0);
}

TEST_CASE("a new pack's meshes replace the last's when packed, keep its cache file, or both go") {
    Rig rig;
    rig.core.resize(64, 48, 1.0f);
    rig.openMesh();
    REQUIRE(rig.core.frame().has_value());
    rig.core.setAnnotations(meshLayer("m", 5.0));
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.host.meshes.size() == 1);
    packFor(rig, rig.host.meshes[0].first, rig.host.meshes[0].second);
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneOccurrences == 2);
    // Packed, the cache is kept to its budget, sparing the open file's and the meshes' own.
    REQUIRE_FALSE(rig.host.evictions.empty());
    CHECK(std::find(rig.host.evictions.back().begin(), rig.host.evictions.back().end(),
                    "/cache/mesh.geoblob") != rig.host.evictions.back().end());

    // Another pack, failed: the last meshes aren't the layer's, and go too.
    rig.core.setAnnotations(meshLayer("m", 9.0));
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.host.meshes.size() == 2);
    CHECK(rig.renderer.sceneOccurrences == 2);
    rig.core.importFinished(rig.host.meshes[1].first, {false, false, "no room", ""});
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneOccurrences == 1);
    CHECK(rig.renderer.words.size() == 1);

    // A layer with fewer items, while the last meshes are still drawn: never past its items.
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "m", "title": "M",
        "items": [{"id": "spot", "title": "S", "shapes": [{"kind": "point", "at": [0, 0, 0]}]},
                  {"id": "late", "title": "L", "shapes": [{"kind": "mesh",
          "positions": [0, 0, 0, 2, 0, 0, 0, 2, 0], "triangles": [0, 1, 2]}]}]})");
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.host.meshes.size() == 3);
    packFor(rig, rig.host.meshes[2].first, rig.host.meshes[2].second);
    REQUIRE(rig.core.frame().has_value());
    REQUIRE(rig.renderer.words.size() == 2);
    rig.core.setAnnotations(R"({"schema": "geometryview.annotations/1", "id": "m", "title": "M",
        "items": [{"id": "only", "title": "O", "shapes": [{"kind": "mesh",
          "positions": [0, 0, 0, 1, 0, 0, 0, 1, 0], "triangles": [0, 1, 2]}]}]})");
    REQUIRE(rig.core.frame().has_value());
    CHECK(rig.renderer.sceneOccurrences == 2);
    CHECK((rig.renderer.words[1].flags & kStateHidden) != 0); // its item is gone
    rig.renderer.pixel = render::PixelHit{rig.renderer.annotationIds, 10.0};
    rig.core.pointer({GeoPointerMove, GeoButtonNone, 20, 20, 0, 0, 20.0}); // over it: no item
    rig.core.frame();
    rig.core.pointer({GeoPointerDown, GeoButtonLeft, 20, 20, 0, 0, 21.0});
    rig.core.pointer({GeoPointerUp, GeoButtonLeft, 20, 20, 0, 0, 21.05});
    rig.core.frame();
}

TEST_CASE("a time step of a field over a large mesh: values alone, or the shape too") {
    // A sheet of 300 by 300 points, 178,802 triangles: a solver's surface, drawn as a drawing.
    constexpr u32 kSide = 300;
    const auto drawingAt = [&](double lift, double phase) {
        std::string positions, values, triangles;
        positions.reserve(kSide * kSide * 30);
        for (u32 j = 0; j < kSide; ++j) {
            for (u32 i = 0; i < kSide; ++i) {
                const double h = std::sin(i * 0.05 + phase) * std::cos(j * 0.04);
                positions += std::format("{}{}, {}, {}", positions.empty() ? "" : ", ", i * 0.5,
                                         j * 0.5, lift * h);
                values += std::format("{}{:.4f}", values.empty() ? "" : ", ", h);
                if (i + 1 < kSide && j + 1 < kSide) {
                    const u32 a = j * kSide + i, b = a + 1, c = a + kSide, d = c + 1;
                    triangles += std::format("{}{}, {}, {}, {}, {}, {}",
                                             triangles.empty() ? "" : ", ", a, b, d, a, d, c);
                }
            }
        }
        return std::format(R"({{"id": "sim", "items": [{{"kind": "mesh", "id": "sheet",
            "positions": [{}], "triangles": [{}], "field": {{"values": [{}], "map": "coolwarm",
            "range": [-1, 1]}}}}]}})",
                           positions, triangles, values);
    };
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) {
        return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    };
    Rig rig;
    rig.core.resize(640, 480, 1.0f);
    rig.openMesh();
    REQUIRE(rig.core.frame().has_value());

    const std::string first = drawingAt(4.0, 0.0);
    Clock::time_point start = Clock::now();
    rig.core.setDrawing("c1", 1, first);
    REQUIRE(rig.core.frame().has_value());
    const double read = ms(start);
    REQUIRE(rig.host.meshes.size() == 1);
    start = Clock::now();
    packFor(rig, rig.host.meshes[0].first, rig.host.meshes[0].second);
    const double packed = ms(start);
    start = Clock::now();
    REQUIRE(rig.core.frame().has_value());
    const double shown = ms(start);
    REQUIRE(rig.renderer.words.size() == 2);
    CHECK((rig.renderer.words[1].flags & kStateField) != 0);

    // Values alone: read, found at the packed vertices, and the palette sent; nothing packed.
    const std::string next = drawingAt(4.0, 0.3);
    std::string values = drawingAt(4.0, 0.0);
    {
        // The same positions, the next values.
        const usize from = next.find("\"values\"");
        values = values.substr(0, values.find("\"values\"")) + next.substr(from);
    }
    start = Clock::now();
    rig.core.setDrawing("c1", 2, values);
    REQUIRE(rig.core.frame().has_value());
    const double step = ms(start);
    CHECK(rig.host.meshes.size() == 1);

    // Values alone, the mesh kept by its id: a tenth of the text, and of the time.
    const std::string kept =
        R"({"id": "sim", "items": [{"kind": "mesh", "id": "sheet", "field": )" +
        next.substr(next.find("{\"values\""));
    start = Clock::now();
    rig.core.setDrawing("c1", 4, kept);
    REQUIRE(rig.core.frame().has_value());
    const double keptStep = ms(start);
    CHECK(rig.host.meshes.size() == 1);
    CHECK((rig.renderer.words[1].flags & kStateField) != 0);

    // The shape too: read, packed again, and the last drawn until it is.
    start = Clock::now();
    rig.core.setDrawing("c1", 3, next);
    REQUIRE(rig.core.frame().has_value());
    const double reread = ms(start);
    REQUIRE(rig.host.meshes.size() == 2);
    CHECK(rig.renderer.sceneOccurrences == 2);
    start = Clock::now();
    packFor(rig, rig.host.meshes[1].first, rig.host.meshes[1].second);
    REQUIRE(rig.core.frame().has_value());
    const double repacked = ms(start);
    MESSAGE(std::format("a {:.1f} MB drawing of {} points: read {:.1f} ms, packed {:.1f} ms, "
                        "shown {:.1f} ms; a step of values {:.1f} ms, or {:.1f} ms in {:.2f} MB "
                        "with the mesh kept; of shape {:.1f} ms read, {:.1f} ms packed and shown",
                        double(first.size()) / 1e6, kSide * kSide, read, packed, shown, step,
                        keptStep, double(kept.size()) / 1e6, reread, repacked));
}
